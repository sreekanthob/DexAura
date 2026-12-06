#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <tlhelp32.h>
#include <appmodel.h>
#include <shlobj.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <memory>
#include <vector>
#include "Usage.h"
#include "UsageData.h"
#include "LiveApps.h"
#include "SpringMotion.h"
#include "WaterPanel.h"
#include "PanelText.h"
#include "Settings.h"
#include "Activity.h"
#include "DailyReport.h"
#include "LiquidGlass.h"

namespace {
using namespace Gdiplus;

constexpr int panel_width = 324, panel_height = 576;
constexpr int details_id = 10, enable_id = 13, task_id = 20;
constexpr int controls[]{details_id, enable_id, task_id, task_id + 1, task_id + 2};
constexpr UINT_PTR motion_timer = 1;
constexpr UINT_PTR watch_timer = 2;
constexpr UINT dismiss_panel = WM_APP + 5;
constexpr float panel_radius = 17.f;
constexpr float tank_radius = 15.f;
const RectF tank(16, 16, 292, 278);
const wchar_t panel_class[] = L"NetMeter.DataUsage";
constexpr wchar_t usage_key[] = L"Software\\NetMeter";
constexpr wchar_t usage_value[] = L"TodayNetworkTotal";
constexpr wchar_t live_usage_value[] = L"TodayNetworkLiveV1";
struct SavedTotal { ULONGLONG received, sent; DWORD day, version; };

HWND panel;
HWND panel_anchor;
HHOOK outside_clicks;
WPARAM panel_generation;
ULONG_PTR graphics_token;
bool shell_initialized;
UINT dpi = 96;
UsageSnapshot latest;
UsageSnapshot live_total;
ULONGLONG fallback_received, fallback_sent, last_live_save;
DWORD sample_day;
BOOL hotspot_active;
ULONGLONG hotspot_received, hotspot_sent;
LiveApps live, live_sample;
HANDLE live_setup;
DWORD setup_error;
int hovered, pressed, focused;
bool tasks_enabled[top_app_count];
std::wstring task_identities[top_app_count];
std::wstring pressed_identity;
ULONGLONG last_live_read, last_live_data, last_live_traffic;
ULONGLONG hover_inside;
ULONGLONG last_request;
bool waiting;
bool opened_from_menu;
bool confirming;
bool motion_allowed = true;
UINT motion_period;
RECT panel_bounds{};
ULONGLONG animation_epoch, impulse_at;
float impulse_x = .5f;
LiquidGlassBackdrop backdrop;
float glare_x = 0.25f, glare_y = 0.15f;
POINT capture_pos{0, 0};

using OwnedHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

SpringMotion liquid_level;

bool loading_apps()
{
    return live_setup || live.status == AppMonitorStatus::starting;
}

void update_motion()
{
    if (!panel || !IsWindowVisible(panel))
        return;
    const auto now = GetTickCount64();
    const bool moving = liquid_level.active(now) || (impulse_at && now - impulse_at < 1100);
    const UINT period = !motion_allowed ? 0 : moving ? 16 :
        (waiting && !live_total.available) || loading_apps() ? 67 : 0;
    if (period == motion_period)
        return;
    if (period)
        motion_period = SetTimer(panel, motion_timer, period, nullptr) ? period : 0;
    else {
        KillTimer(panel, motion_timer);
        motion_period = 0;
    }
}

double usage_fraction()
{
    const auto total = latest_meter_usage();
    return total.available ? static_cast<double>(total.received + total.sent) / usage_current_limit() : 0;
}

void update_water_level()
{
    liquid_level.retarget((std::min)(1.0, usage_fraction()), GetTickCount64(), motion_allowed ? 410 : 0);
    update_motion();
}

bool process_matches(HANDLE process, const AppUsage &app)
{
    if (app.package) {
        wchar_t family[MAX_PATH];
        UINT32 length = ARRAYSIZE(family);
        return GetPackageFamilyName(process, &length, family) == ERROR_SUCCESS &&
               _wcsicmp(family, app.identity.c_str()) == 0;
    }
    wchar_t path[32768];
    DWORD length = ARRAYSIZE(path);
    const DWORD format = app.identity.rfind(L"\\", 0) == 0 ? PROCESS_NAME_NATIVE : 0;
    return QueryFullProcessImageNameW(process, format, path, &length) &&
           _wcsicmp(path, app.identity.c_str()) == 0;
}

bool process_can_end(HANDLE process, PSID own_user, const wchar_t *system_root)
{
    BOOL critical = TRUE;
    if (!IsProcessCritical(process, &critical) || critical)
        return false;
    wchar_t image[32768];
    DWORD size = ARRAYSIZE(image);
    if (!QueryFullProcessImageNameW(process, 0, image, &size))
        return false;
    const size_t system_length = wcslen(system_root);
    if (_wcsnicmp(image, system_root, system_length) == 0 && image[system_length] == L'\\')
        return false;
    HANDLE token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return false;
    OwnedHandle token_handle(token, CloseHandle);
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    return GetTokenInformation(token, TokenUser, user, sizeof(user), &size) &&
           EqualSid(own_user, reinterpret_cast<TOKEN_USER *>(user)->User.Sid);
}

std::vector<OwnedHandle> find_tasks(const AppUsage &app, bool first_only)
{
    std::vector<OwnedHandle> matches;
    if (app.identity.empty())
        return matches;
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return matches;
    OwnedHandle token_handle(token, CloseHandle);
    alignas(TOKEN_USER) BYTE own_user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD info_size, this_session;
    wchar_t system_root[MAX_PATH];
    UINT root_length = GetWindowsDirectoryW(system_root, ARRAYSIZE(system_root));
    if (!root_length || root_length >= ARRAYSIZE(system_root) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &this_session) ||
        !GetTokenInformation(token, TokenUser, own_user, sizeof(own_user), &info_size))
        return matches;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return matches;
    OwnedHandle snapshot_handle(snapshot, CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    auto executable = app.identity.substr(app.identity.find_last_of(L'\\') + 1);
    for (BOOL valid = Process32FirstW(snapshot, &entry); valid; valid = Process32NextW(snapshot, &entry)) {
        DWORD pid = entry.th32ProcessID;
        DWORD session;
        if (!pid || pid == GetCurrentProcessId() ||
            (!app.package && _wcsicmp(entry.szExeFile, executable.c_str()) != 0) ||
            !ProcessIdToSessionId(pid, &session) || session != this_session)
            continue;
        OwnedHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE |
                                       SYNCHRONIZE, FALSE, pid), CloseHandle);
        if (!process || !process_matches(process.get(), app) ||
            !process_can_end(process.get(), reinterpret_cast<TOKEN_USER *>(own_user)->User.Sid, system_root))
            continue;
        matches.push_back(std::move(process));
        if (first_only)
            break;
    }
    return matches;
}

void refresh_task_actions()
{
    for (int index = 0; index < top_app_count; ++index) {
        const auto &app = live.apps[index];
        if (task_identities[index] != app.identity)
            tasks_enabled[index] = !app_is_ssh(app) && !find_tasks(app, true).empty();
        task_identities[index] = app.identity;
    }
}

void end_app(int index)
{
    auto app = live.apps[index];
    auto tasks = find_tasks(app, false);
    confirming = true;
    if (tasks.empty()) {
        MessageBoxW(panel, L"This app has no running tasks that DexAura can end.",
                    L"End task", MB_OK | MB_ICONINFORMATION);
    } else {
        auto message = L"End all " + std::to_wstring(tasks.size()) + L" matching task";
        message += tasks.size() == 1 ? L" for " : L"s for ";
        message += app.name + L"? Unsaved work may be lost.";
        if (MessageBoxW(panel, message.c_str(), L"End task",
                        MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) {
            bool failed = false;
            // Keep the checked handles open through confirmation so recycled PIDs cannot be selected.
            for (const auto &task : tasks) {
                if (WaitForSingleObject(task.get(), 0) == WAIT_TIMEOUT &&
                    !TerminateProcess(task.get(), 1))
                    failed = true;
            }
            if (failed)
                MessageBoxW(panel, L"Some tasks could not be ended.", L"End task",
                            MB_OK | MB_ICONINFORMATION);
        }
    }
    confirming = false;
    task_identities[index].clear();
    refresh_task_actions();
    InvalidateRect(panel, nullptr, FALSE);
}

int scaled(int value)
{
    return MulDiv(value, static_cast<int>(dpi), 96);
}

void box(Graphics &g, RectF rect, REAL radius, Color color, const Color *outline = nullptr)
{
    GraphicsPath path;
    rounded_panel_path(path, rect, radius);
    SolidBrush brush(color);
    g.FillPath(&brush, &path);
    if (outline) {
        Pen pen(*outline, 1);
        g.DrawPath(&pen, &path);
    }
}

void label(PanelLabels &labels, const wchar_t *text, RectF bounds, REAL size, Color color,
           PanelWeight weight = PanelWeight::normal, StringAlignment align = StringAlignmentNear)
{
    if (*text)
        labels.push_back({text, bounds, size, color, weight, align});
}

void format_bytes(unsigned long long bytes, wchar_t (&output)[32])
{
    double value = static_cast<double>(bytes);
    const wchar_t *units[]{L"B", L"KB", L"MB", L"GB", L"TB"};
    int unit = 0;
    while (value >= 1000 && unit + 1 < static_cast<int>(ARRAYSIZE(units))) {
        value /= 1000;
        ++unit;
    }
    int precision = !unit ? 0 : value < 10 ? 2 : value < 100 ? 1 : 0;
    swprintf(output, ARRAYSIZE(output), L"%.*f %ls", precision, value, units[unit]);
}

struct Logo {
    std::wstring identity;
    std::wstring display_name;
    std::unique_ptr<Bitmap> image;
    bool dark;
};
std::vector<Logo> logos;

std::unique_ptr<Bitmap> transparent_icon(HICON icon)
{
    constexpr int edge = 40;
    DWORD on_black[edge * edge];
    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = edge;
    format.bmiHeader.biHeight = -edge;
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(nullptr);
    void *bits = nullptr;
    HBITMAP surface = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
    std::unique_ptr<Bitmap> image;
    if (dc && surface) {
        const auto previous = SelectObject(dc, surface);
        PatBlt(dc, 0, 0, edge, edge, BLACKNESS);
        DrawIconEx(dc, 0, 0, icon, edge, edge, 0, nullptr, DI_NORMAL);
        GdiFlush();
        memcpy(on_black, bits, sizeof(on_black));
        PatBlt(dc, 0, 0, edge, edge, WHITENESS);
        DrawIconEx(dc, 0, 0, icon, edge, edge, 0, nullptr, DI_NORMAL);
        GdiFlush();
        image = std::make_unique<Bitmap>(edge, edge, PixelFormat32bppPARGB);
        BitmapData pixels{};
        Rect bounds(0, 0, edge, edge);
        if (image->LockBits(&bounds, ImageLockModeWrite, PixelFormat32bppPARGB, &pixels) == Ok) {
            const auto *on_white = static_cast<const DWORD *>(bits);
            for (int y = 0; y < edge; ++y) {
                auto *row = reinterpret_cast<DWORD *>(static_cast<BYTE *>(pixels.Scan0) + pixels.Stride * y);
                for (int x = 0; x < edge; ++x) {
                    const DWORD dark = on_black[y * edge + x], light = on_white[y * edge + x];
                    // The change between white and black shows how much background came through.
                    const int background = (std::max)({0, int(GetRValue(light)) - GetRValue(dark),
                        int(GetGValue(light)) - GetGValue(dark), int(GetBValue(light)) - GetBValue(dark)});
                    row[x] = (static_cast<DWORD>(255 - background) << 24) | (dark & 0xffffff);
                }
            }
            image->UnlockBits(&pixels);
        } else {
            image.reset();
        }
        SelectObject(dc, previous);
    }
    if (surface)
        DeleteObject(surface);
    if (dc)
        DeleteDC(dc);
    return image;
}

std::unique_ptr<Bitmap> packaged_logo(const AppUsage &app, std::wstring &display_name)
{
    if (app.app_id.empty())
        return nullptr;
    IShellItem *item = nullptr;
    const auto shell_path = L"shell:AppsFolder\\" + app.app_id;
    if (FAILED(SHCreateItemFromParsingName(shell_path.c_str(), nullptr, IID_PPV_ARGS(&item))))
        return nullptr;
    PWSTR name;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name))) {
        if (name && *name)
            display_name = name;
        CoTaskMemFree(name);
    }
    IShellItemImageFactory *factory = nullptr;
    const auto result = item->QueryInterface(IID_PPV_ARGS(&factory));
    item->Release();
    if (FAILED(result))
        return nullptr;
    HBITMAP handle = nullptr;
    factory->GetImage(SIZE{32, 32}, SIIGBF_ICONONLY, &handle);
    factory->Release();
    if (!handle)
        return nullptr;
    BITMAP info{};
    if (!GetObjectW(handle, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0) {
        DeleteObject(handle);
        return nullptr;
    }
    auto image = std::make_unique<Bitmap>(info.bmWidth, info.bmHeight, PixelFormat32bppPARGB);
    Rect bounds(0, 0, info.bmWidth, info.bmHeight);
    BitmapData pixels{};
    bool loaded = false;
    if (image->LockBits(&bounds, ImageLockModeWrite, PixelFormat32bppPARGB, &pixels) == Ok) {
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(format.bmiHeader);
        format.bmiHeader.biWidth = info.bmWidth;
        format.bmiHeader.biHeight = -info.bmHeight;
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        HDC dc = GetDC(nullptr);
        if (dc)
            loaded = GetDIBits(dc, handle, 0, info.bmHeight, pixels.Scan0, &format, DIB_RGB_COLORS) != 0;
        image->UnlockBits(&pixels);
        if (dc)
            ReleaseDC(nullptr, dc);
    }
    DeleteObject(handle);
    if (!loaded)
        return nullptr;
    return image;
}

const Logo &app_visual(const AppUsage &app)
{
    for (const auto &logo : logos)
        if (logo.identity == app.identity)
            return logo;

    auto display_name = app.name;
    auto image = app_is_ssh(app) ? nullptr : packaged_logo(app, display_name);
    if (!image && !app_is_ssh(app) && app_has_custom_icon(app.path)) {
        SHFILEINFOW info{};
        if (SHGetFileInfoW(app.path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON) &&
            info.hIcon) {
            image = transparent_icon(info.hIcon);
            DestroyIcon(info.hIcon);
        }
    }
    int light_pixels = 0, dark_pixels = 0;
    if (image) {
        const auto width = image->GetWidth(), height = image->GetHeight();
        for (UINT y = 0; y < height; y += (std::max)(1u, height / 10))
            for (UINT x = 0; x < width; x += (std::max)(1u, width / 10)) {
                Color swatch;
                if (image->GetPixel(x, y, &swatch) == Ok && swatch.GetAlpha() >= 128) {
                    if (54 * swatch.GetRed() + 183 * swatch.GetGreen() + 19 * swatch.GetBlue() < 95 * 256)
                        ++dark_pixels;
                    else
                        ++light_pixels;
                }
            }
    }
    if ((!light_pixels && !dark_pixels) || (app_is_chatgpt(app) && !light_pixels && dark_pixels >= 70))
        image.reset();
    if (logos.size() >= 24)
        logos.clear();
    logos.push_back({app.identity, std::move(display_name), std::move(image), dark_pixels > light_pixels * 2});
    return logos.back();
}

REAL usage_row_top(int index)
{
    return 352.f + 44.f * index;
}

RectF button_rect(int id)
{
    switch (id) {
    case details_id: return RectF(178, 314, 113, 25);
    case enable_id: return RectF(76, 427, 172, 30);
    default: return RectF(225, usage_row_top(id - task_id) + 8, 67, 26);
    }
}

bool is_enabled(int id)
{
    if (id >= task_id && id < task_id + top_app_count)
        return tasks_enabled[id - task_id];
    if (id == enable_id)
        return live.status == AppMonitorStatus::unavailable && !live_setup;
    return id == details_id;
}

void draw_control(Graphics &g, PanelLabels &labels, int id, const wchar_t *text)
{
    const RectF bounds = button_rect(id);
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme(theme);
    const bool enabled = is_enabled(id);
    const REAL radius = (std::min)(11.f, bounds.Height / 2);
    const bool colored = enabled && pressed == id;
    const auto fill = colored ? theme.hero_badge : enabled && hovered == id ? theme.control_hover : theme.control;
    const BYTE alpha = static_cast<BYTE>(glass ? (enabled ? 170 : 100) : (enabled ? 255 : 136));
    const Color rim(56, 255, 255, 255);
    box(g, bounds, radius, panel_color(fill, alpha), glass ? &rim : nullptr);

    const unsigned r = (fill >> 16) & 0xffu;
    const unsigned g_chan = (fill >> 8) & 0xffu;
    const unsigned b = fill & 0xffu;
    const unsigned fill_luma = (54u * r + 183u * g_chan + 19u * b) >> 8;
    const unsigned pressed_ink = fill_luma > 150u ? 0x0f141e : 0xffffff;

    const bool keyboard_focus = GetFocus() == panel && focused == id;
    if (keyboard_focus) {
        const auto focus = panel_color(colored ? pressed_ink : theme.accent);
        box(g, bounds, radius, Color(0, 255, 255, 255), &focus);
    }

    label(labels, text, bounds, id == enable_id ? 13.f : 12.5f,
          panel_color(colored ? pressed_ink : !enabled ? theme.muted : theme.accent),
          PanelWeight::semibold, StringAlignmentCenter);
}

void format_speed(ULONGLONG bytes, wchar_t (&text)[48], wchar_t arrow)
{
    wchar_t value[40]{};
    settings_format_speed(value, ARRAYSIZE(value), static_cast<double>(bytes));
    swprintf(text, ARRAYSIZE(text), L"%lc %ls", arrow, value);

}

void spinner(Graphics &g, REAL x, REAL y, REAL radius, ULONGLONG now, unsigned rgb)
{
    RectF bounds(x - radius, y - radius, radius * 2, radius * 2);
    Pen track(panel_color(rgb, 53), 1.7f);
    Pen arc(panel_color(rgb), 1.7f);
    arc.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    g.DrawEllipse(&track, bounds);
    g.DrawArc(&arc, bounds, motion_allowed ? static_cast<REAL>(now % 960) * 360.f / 960.f : -90.f, 105.f);
}

void draw_panel(Graphics &g, PanelLabels &labels)
{
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.ScaleTransform(dpi / 96.0f, dpi / 96.0f);
    const auto now = GetTickCount64();
    const auto &theme = current_theme();
    const auto ink = panel_color(theme.ink), muted = panel_color(theme.muted);
    const auto accent = panel_color(theme.accent);
    const float elapsed = motion_allowed ? static_cast<float>(now - animation_epoch) / 1000.f : .4f;
    const float ripple = impulse_at ? static_cast<float>(now - impulse_at) / 1000.f : -1.f;
    const auto latest = latest_meter_usage();
    const bool loading_total = waiting && !latest.available;
    const auto used = latest.received + latest.sent;
    const double fraction = usage_fraction();
    const bool at_limit = latest.available && used >= usage_current_limit();
    draw_water(g, tank, tank_radius, latest.available ? liquid_level.at(now) : -1,
               elapsed, ripple, impulse_x, motion_allowed, at_limit);
    SYSTEMTIME local;
    GetLocalTime(&local);
    const wchar_t *greeting = local.wHour < 5 || local.wHour >= 22 ? L"Good night" :
        local.wHour < 12 ? L"Good morning" : local.wHour < 17 ? L"Good afternoon" : L"Good evening";
    label(labels, greeting, RectF(34, 25, 260, 32), 24, ink, PanelWeight::normal);
    label(labels, L"Today’s data", RectF(35, 59, 250, 17), 12.5f, muted, PanelWeight::semibold);
    if (loading_total) {
        spinner(g, 261.f, 84.f, 7.5f, now, theme.accent);
    } else if (latest.available && !at_limit) {
        wchar_t percent[20];
        swprintf(percent, ARRAYSIZE(percent), L"%d%%", static_cast<int>(fraction * 100));
        const RectF badge(130, 271, 64, 18);
        const double cur_level = liquid_level.at(now);
        const float water_height = 33.f + static_cast<float>((std::min)(cur_level, 1.0)) * (tank.Height - 169.f);
        const unsigned wr = (theme.water_bottom >> 16) & 0xffu;
        const unsigned wg = (theme.water_bottom >> 8) & 0xffu;
        const unsigned wb = theme.water_bottom & 0xffu;
        const unsigned water_luma = (54u * wr + 183u * wg + 19u * wb) >> 8;
        const bool use_ink = is_liquid_glass_theme(theme) ||
                             (is_dark_theme(theme) && water_height < 25.f) ||
                             water_luma < 135u;
        label(labels, percent, badge, 13, use_ink ? ink : panel_color(0x202830),
              PanelWeight::bold, StringAlignmentCenter);
    }

    wchar_t used_text[32] = L"\u2014", limit[32], budget[100];
    if (latest.available)
        format_bytes(used, used_text);
    const std::wstring usage_text = (latest.estimated ? L"~" : L"") + std::wstring(used_text);
    format_bytes(usage_current_limit(), limit);
    swprintf(budget, ARRAYSIZE(budget), L"Daily Limit  \u00b7  %ls", limit);
    label(labels, loading_total ? L"Reading today\u2019s data\u2026" : usage_text.c_str(), RectF(34, 74, 240, 42),
          loading_total ? 16 : 38, ink, PanelWeight::semibold);
    label(labels, budget, RectF(35, 117, 255, 21), 14, ink, PanelWeight::normal);

    Pen separator(is_liquid_glass_theme(theme) ? Color(36, 255, 255, 255) : panel_color(theme.border), 1);
    label(labels, L"Current Usage", RectF(32, 312, 145, 31), 20, ink, PanelWeight::semibold);
    draw_control(g, labels, details_id, L"Dashboard  \u203a");
    bool any = false;
    for (int index = 0; index < top_app_count; ++index) {
        const auto &app = live.apps[index];
        if (app.name.empty())
            break;
        any = true;
        REAL y = usage_row_top(index);
        if (index)
            g.DrawLine(&separator, 67.f, y - 1, 291.f, y - 1);
        const auto &visual = app_visual(app);
        if (visual.image) {
            if (visual.dark) {
                const bool dark_ui = is_dark_theme(theme) || is_liquid_glass_theme(theme);
                box(g, RectF(30, y + 4, 32, 32), dark_ui ? 6.f : 4.f,
                    panel_color(0xffffff, static_cast<BYTE>(dark_ui ? 210 : 255)));
            }
            GraphicsPath mask;
            rounded_panel_path(mask, RectF(32, y + 6, 28, 28), 4.f);
            const auto icon_state = g.Save();
            g.SetClip(&mask, CombineModeIntersect);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.DrawImage(visual.image.get(), RectF(32, y + 6, 28, 28));
            g.Restore(icon_state);
        } else {
            const RectF mark(30, y + 4, 32, 32);
            panel_gradient(g, mark, 4, theme.hero_top, theme.hero_bottom);
            label(labels, app_initial(app).c_str(), mark, 15, ink, PanelWeight::bold, StringAlignmentCenter);
        }
        label(labels, visual.display_name.c_str(), RectF(68, y, 153, 23), 14.5f, ink, PanelWeight::semibold);
        wchar_t down[48], up[48];
        format_speed(app.received, down, L'\u2193');
        format_speed(app.sent, up, L'\u2191');
        label(labels, down, RectF(68, y + 20, 75, 19), 13, accent, PanelWeight::bold);
        label(labels, up, RectF(146, y + 20, 76, 19), 13, accent, PanelWeight::bold);
        if (is_enabled(task_id + index))
            draw_control(g, labels, task_id + index, L"End task");
    }
    if (!any) {
        const wchar_t *state = L"No active app traffic right now.";
        wchar_t error[100];
        if (loading_apps()) {
            state = L"Waiting for live app traffic.";
        } else if (live.status == AppMonitorStatus::failed || setup_error) {
            swprintf(error, ARRAYSIZE(error), L"Windows tracing error (%lu).",
                     setup_error ? setup_error : live.error);
            state = error;
        } else if (live.status == AppMonitorStatus::unavailable) {
            state = L"Enable live speeds to see app traffic.";
        }
        label(labels, state, RectF(32, loading_apps() ? 395.f : 385.f, 260, 31), 14,
              ink, PanelWeight::normal, StringAlignmentCenter);
        if (is_enabled(enable_id))
            draw_control(g, labels, enable_id, L"Enable live speeds");
    }
    g.DrawLine(&separator, 32, 493, 292, 493);
    label(labels, L"Screen on today", RectF(32, 496, 143, 25), 13, muted, PanelWeight::semibold);
    bool estimated = false;
    const auto screen_seconds = activity_screen_seconds(&estimated);
    const auto screen = (estimated ? L"~" : L"") + format_activity_time(screen_seconds);
    label(labels, screen.c_str(), RectF(188, 496, 104, 25), 13, ink, PanelWeight::semibold,
          StringAlignmentFar);
    if (hotspot_active) {
        wchar_t down[48], up[48], line[118];
        format_speed(hotspot_received, down, L'\u2193');
        format_speed(hotspot_sent, up, L'\u2191');
        swprintf(line, ARRAYSIZE(line), L"Hotspot  %ls   %ls", down, up);
        label(labels, line, RectF(25, 542, 274, 20), 12.5f, muted, PanelWeight::semibold, StringAlignmentCenter);
        return;
    }
    const bool refreshing = waiting && latest.available;
    const wchar_t *note = refreshing ? (latest.provisional ? L"Checking other saved networks\u2026" :
        L"Updating today\u2019s total\u2026") :
        loading_total ? L"" : latest.partial ? L"Some daily usage totals are unavailable." :
        !latest.available ? L"Today\u2019s usage is unavailable." :
        live.status == AppMonitorStatus::active ? L"App speeds refresh every second." : L"";
    if (refreshing)
        spinner(g, 26.f, 553.f, 4.8f, now, theme.accent);
    label(labels, note, refreshing ? RectF(40, 543, 261, 20) : RectF(23, 543, 278, 20),
          12.5f, muted, PanelWeight::normal, refreshing ? StringAlignmentNear : StringAlignmentCenter);
}

struct PanelSurface {
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ previous = nullptr;
    DWORD *pixels = nullptr;
    int width = 0, height = 0;

    void release() {
        if (dc && previous)
            SelectObject(dc, previous);
        if (dib)
            DeleteObject(dib);
        if (dc)
            DeleteDC(dc);
        *this = {};
    }

    bool ensure(int w, int h) {
        if (pixels && w == width && h == height)
            return true;
        release();
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(format.bmiHeader);
        format.bmiHeader.biWidth = w;
        format.bmiHeader.biHeight = -h;
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        void *bits = nullptr;
        dc = CreateCompatibleDC(nullptr);
        if (dc)
            dib = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !dib) {
            release();
            return false;
        }
        previous = SelectObject(dc, dib);
        pixels = static_cast<DWORD *>(bits);
        width = w;
        height = h;
        return true;
    }
};

PanelSurface frame_surface;
std::vector<DWORD> panel_background;
UINT paint_dpi;
unsigned paint_theme;

void paint_panel(HWND window)
{
    const int width = scaled(panel_width), height = scaled(panel_height);
    if (!frame_surface.ensure(width, height))
        return;

    const auto &theme = current_theme();
    const bool glass_theme = is_liquid_glass_theme(theme);
    const bool rebuild_bg = panel_background.empty() || paint_dpi != dpi ||
                            paint_theme != settings_theme() ||
                            (glass_theme && (capture_pos.x != panel_bounds.left ||
                                             capture_pos.y != panel_bounds.top));

    Bitmap bitmap(width, height, width * 4, PixelFormat32bppPARGB,
                  reinterpret_cast<BYTE *>(frame_surface.pixels));
    if (rebuild_bg) {
        if (glass_theme) {
            if (!backdrop.ready()) {
                backdrop.ensure_wallpaper_monitor(
                    MonitorFromWindow(panel_anchor ? panel_anchor : window, MONITOR_DEFAULTTONEAREST));
            }
            std::vector<DWORD> src_pixels;
            if (!backdrop.sample_region(panel_bounds.left, panel_bounds.top, width, height, src_pixels) ||
                src_pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
                src_pixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0xff161b2au);
            }
            LiquidGlassConfig cfg;
            cfg.scale = -105.0f;
            cfg.chroma = 6.0f;
            cfg.border = 0.065f;
            cfg.map_blur = 11.0f;
            cfg.blur = 3.5f;
            cfg.saturate = 1.5f;
            cfg.radius = panel_radius;
            cfg.tint_top = 0x0e0e16u;
            cfg.tint_top_alpha = 0.24f;
            cfg.tint_bottom = 0x0e0e16u;
            cfg.tint_bottom_alpha = 0.42f;
            cfg.draw_glare = false;
            const RECT region_px{scaled(1), scaled(1), width - scaled(1), height - scaled(1)};
            ZeroMemory(frame_surface.pixels, static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(DWORD));
            apply_liquid_glass_pixels(src_pixels.data(), width, height,
                                      frame_surface.pixels, width, height,
                                      region_px, dpi, cfg, true);

            Graphics background(&bitmap);
            background.SetSmoothingMode(SmoothingModeAntiAlias);
            background.ScaleTransform(dpi / 96.f, dpi / 96.f);
            auto draw_glass_card = [&](RectF rect, float rad) {
                GraphicsPath card_path;
                rounded_panel_path(card_path, rect, rad);
                LinearGradientBrush frost(rect, Color(92, 22, 28, 42), Color(125, 14, 18, 30),
                                          LinearGradientModeVertical);
                background.FillPath(&frost, &card_path);
                Pen rim(Color(46, 255, 255, 255), 1.0f);
                background.DrawPath(&rim, &card_path);

                const float d = rad * 2.f;
                GraphicsPath top_arc;
                top_arc.AddArc(rect.X + 0.5f, rect.Y + 0.5f, d, d, 200.f, 70.f);
                top_arc.AddLine(rect.X + 0.5f + rad, rect.Y + 0.5f,
                                rect.GetRight() - 0.5f - rad, rect.Y + 0.5f);
                top_arc.AddArc(rect.GetRight() - 0.5f - d, rect.Y + 0.5f, d, d, 270.f, 70.f);
                Pen highlight(Color(68, 255, 255, 255), 1.0f);
                highlight.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                background.DrawPath(&highlight, &top_arc);
            };
            draw_glass_card(tank, tank_radius);
            draw_glass_card(RectF(16, 305, 292, 230), 15.f);
            background.Flush(FlushIntentionSync);
        } else {
            Graphics background(&bitmap);
            background.Clear(Color(0, 0, 0, 0));
            background.SetSmoothingMode(SmoothingModeAntiAlias);
            background.ScaleTransform(dpi / 96.f, dpi / 96.f);
            panel_gradient(background, RectF(1, 1, panel_width - 2.f, panel_height - 2.f), panel_radius,
                           theme.canvas_top, theme.canvas_bottom);
            panel_gradient(background, tank, tank_radius, theme.hero_top, theme.hero_bottom);
            panel_gradient(background, RectF(16, 305, 292, 230), 15,
                           theme.surface_top, theme.surface_bottom);
            background.Flush(FlushIntentionSync);
        }
        panel_background.assign(frame_surface.pixels, frame_surface.pixels + width * height);
        paint_dpi = dpi;
        paint_theme = settings_theme();
        capture_pos = {panel_bounds.left, panel_bounds.top};
    } else {
        memcpy(frame_surface.pixels, panel_background.data(), panel_background.size() * sizeof(DWORD));
    }

    {
        Graphics canvas(&bitmap);
        if (glass_theme) {
            const auto saved = canvas.Save();
            canvas.SetSmoothingMode(SmoothingModeAntiAlias);
            canvas.ScaleTransform(dpi / 96.f, dpi / 96.f);
            GraphicsPath panel_clip;
            rounded_panel_path(panel_clip, RectF(1.f, 1.f, panel_width - 2.f, panel_height - 2.f), panel_radius);
            canvas.SetClip(&panel_clip, CombineModeIntersect);
            const float gx = glare_x * panel_width;
            const float gy = glare_y * panel_height;
            const float r = 215.f;
            GraphicsPath glare_area;
            glare_area.AddEllipse(gx - r, gy - r, r * 2.f, r * 2.f);
            PathGradientBrush glare_brush(&glare_area);
            glare_brush.SetCenterPoint(PointF(gx, gy));
            glare_brush.SetCenterColor(Color(42, 255, 255, 255));
            Color edge_color[]{Color(0, 255, 255, 255)};
            INT count = 1;
            glare_brush.SetSurroundColors(edge_color, &count);
            REAL factors[]{0.0f, 0.32f, 1.0f};
            REAL positions[]{0.0f, 0.55f, 1.0f};
            glare_brush.SetBlend(factors, positions, 3);
            canvas.FillPath(&glare_brush, &glare_area);
            canvas.Restore(saved);
        }
        PanelLabels labels;
        labels.reserve(22);
        draw_panel(canvas, labels);
        canvas.Flush(FlushIntentionSync);
        draw_panel_text(labels, canvas, frame_surface.pixels, width, height, dpi);
    }

    POINT destination{panel_bounds.left, panel_bounds.top}, source{};
    SIZE dimensions{width, height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(window, nullptr, &destination, &dimensions, frame_surface.dc, &source, 0, &blend, ULW_ALPHA);
}

void hide_panel()
{
    opened_from_menu = false;
    ++panel_generation;
    if (outside_clicks) {
        UnhookWindowsHookEx(outside_clicks);
        outside_clicks = nullptr;
    }
    if (panel && IsWindowVisible(panel)) {
        ShowWindow(panel, SW_HIDE);
        release_panel_text_surface();
        frame_surface.release();
        std::vector<DWORD>().swap(panel_background);
        backdrop.invalidate();
        capture_pos = {0, 0};
        KillTimer(panel, motion_timer);
        KillTimer(panel, watch_timer);
        motion_period = 0;
        close_live_apps();
        live_sample = {};
        ZeroMemory(tasks_enabled, sizeof(tasks_enabled));
        for (auto &identity : task_identities)
            identity.clear();
    }
    last_live_read = 0;
    impulse_at = 0;
    hovered = pressed = focused = 0;
}

LRESULT CALLBACK outside_click(int code, WPARAM message, LPARAM data)
{
    if (code == HC_ACTION && !confirming &&
        (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ||
         message == WM_MBUTTONDOWN || message == WM_XBUTTONDOWN)) {
        const auto point = reinterpret_cast<const MSLLHOOKSTRUCT *>(data)->pt;
        RECT popup{}, anchor{};
        GetWindowRect(panel, &popup);
        GetWindowRect(panel_anchor, &anchor);
        if (!PtInRect(&popup, point) && !PtInRect(&anchor, point))
            PostMessageW(panel, dismiss_panel, panel_generation, 0);
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void update_live(ULONGLONG now)
{
    const ULONGLONG interval = loading_apps() ? 200 : 1000;
    if (last_live_read && now - last_live_read < interval)
        return;
    last_live_read = now;
    if (live_setup && WaitForSingleObject(live_setup, 0) == WAIT_OBJECT_0) {
        GetExitCodeProcess(live_setup, &setup_error);
        CloseHandle(live_setup);
        live_setup = nullptr;
    }
    read_live_apps(live_sample);
    auto next = live_sample;
    if (next.status == AppMonitorStatus::active) {
        last_live_data = now;
        setup_error = 0;
        if (std::any_of(std::begin(next.apps), std::end(next.apps), [](const auto &app) {
                return !app.identity.empty();
            })) {
            last_live_traffic = next.published_at;
        } else if (last_live_traffic && now - last_live_traffic < 3200) {
            for (size_t i = 0; i < ARRAYSIZE(next.apps); ++i) {
                next.apps[i] = live.apps[i];
                next.apps[i].received = next.apps[i].sent = 0;
            }
        }
    } else if (next.status != AppMonitorStatus::failed && live.status == AppMonitorStatus::active &&
               now - last_live_data < 4000) {
        return;
    }
    const bool changed = live.status != next.status || live.error != next.error ||
        !std::equal(std::begin(live.apps), std::end(live.apps), std::begin(next.apps), [](const auto &a, const auto &b) {
            return a.identity == b.identity && a.received == b.received && a.sent == b.sent;
        });
    live = std::move(next);
    const auto first = tasks_enabled[0];
    const auto second = tasks_enabled[1];
    const auto third = tasks_enabled[2];
    refresh_task_actions();
    update_motion();
    if (changed || first != tasks_enabled[0] || second != tasks_enabled[1] || third != tasks_enabled[2] || setup_error)
        InvalidateRect(panel, nullptr, FALSE);
}

PointF panel_point(LPARAM location)
{
    RECT bounds{};
    GetClientRect(panel, &bounds);
    return {GET_X_LPARAM(location) * static_cast<float>(panel_width) / (std::max)(1L, bounds.right),
            GET_Y_LPARAM(location) * static_cast<float>(panel_height) / (std::max)(1L, bounds.bottom)};
}

int control_at(LPARAM location)
{
    const PointF p = panel_point(location);
    for (auto id : controls)
        if (is_enabled(id) && button_rect(id).Contains(p.X, p.Y))
            return id;
    return 0;
}

void run_control(int id)
{
    if (!is_enabled(id))
        return;
    if (id == details_id) {
        hide_panel();
        daily_report_show(panel_anchor);
    } else if (id == enable_id) {
        confirming = true;
        setup_error = 0;
        live_setup = install_live_collector(panel);
        if (!live_setup && GetLastError() != ERROR_CANCELLED)
            setup_error = GetLastError();
        confirming = false;
        last_live_read = 0;
    } else {
        end_app(id - task_id);
    }
    InvalidateRect(panel, nullptr, FALSE);
}

void tab_focus(bool reverse)
{
    int active[ARRAYSIZE(controls)];
    int count = 0, current = -1;
    for (auto id : controls) {
        if (is_enabled(id)) {
            if (id == focused)
                current = count;
            active[count++] = id;
        }
    }
    if (current < 0)
        focused = active[reverse ? count - 1 : 0];
    else
        focused = active[(current + (reverse ? count - 1 : 1)) % count];
    InvalidateRect(panel, nullptr, FALSE);
}

void watch_panel();

LRESULT CALLBACK panel_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint;
        BeginPaint(window, &paint);
        if (IsWindowVisible(window))
            paint_panel(window);
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wparam == motion_timer) {
            update_motion();
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == watch_timer) {
            watch_panel();
            return 0;
        }
        break;
    case WM_MOUSEMOVE: {
        const auto pt = panel_point(lparam);
        const float nx = (std::clamp)(pt.X / static_cast<float>(panel_width), 0.0f, 1.0f);
        const float ny = (std::clamp)(pt.Y / static_cast<float>(panel_height), 0.0f, 1.0f);
        bool dirty = false;
        if (is_liquid_glass_theme() && (std::abs(nx - glare_x) > 0.005f || std::abs(ny - glare_y) > 0.005f)) {
            glare_x = nx;
            glare_y = ny;
            dirty = true;
        }
        int active = control_at(lparam);
        if (hovered != active) {
            hovered = active;
            dirty = true;
        }
        if (dirty)
            InvalidateRect(window, nullptr, FALSE);
        TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, window, 0};
        TrackMouseEvent(&leave);
        SetCursor(LoadCursorW(nullptr, active ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSELEAVE:
        hovered = 0;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        const auto point = panel_point(lparam);
        pressed = control_at(lparam);
        if (!pressed && motion_allowed && tank.Contains(point.X, point.Y) && usage_fraction() > 0) {
            impulse_at = GetTickCount64();
            impulse_x = (point.X - tank.X) / tank.Width;
            update_motion();
        }
        if (pressed) {
            if (pressed >= task_id)
                pressed_identity = live.apps[pressed - task_id].identity;
            SetCapture(window);
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        const int clicked = control_at(lparam);
        const bool same_task = clicked < task_id || pressed_identity == live.apps[clicked - task_id].identity;
        const bool execute = clicked && clicked == pressed && same_task;
        pressed = 0;
        if (GetCapture() == window)
            ReleaseCapture();
        if (execute)
            run_control(clicked);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        pressed = 0;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        switch (wparam) {
        case VK_ESCAPE:
            hide_panel();
            return 0;
        case VK_TAB:
            tab_focus((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            return 0;
        case VK_RETURN:
        case VK_SPACE:
            run_control(focused);
            return 0;
        }
        break;
    case WM_KILLFOCUS:
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE && opened_from_menu && !confirming)
            PostMessageW(window, dismiss_panel, panel_generation, 0);
        break;
    case dismiss_panel:
        if (!confirming && wparam == panel_generation)
            hide_panel();
        return 0;
    case WM_CLOSE:
        hide_panel();
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool ensure_panel(HWND overlay)
{
    if (panel)
        return true;
    if (!graphics_token) {
        GdiplusStartupInput input;
        if (GdiplusStartup(&graphics_token, &input, nullptr) != Ok)
            return false;
        shell_initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = panel_class;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    panel = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED,
                            panel_class, L"DexAura \u2014 Today\u2019s data and live app speeds", WS_POPUP,
                            0, 0, 0, 0, overlay, nullptr, wc.hInstance, nullptr);
    return panel != nullptr;
}

void position_panel(HWND overlay, bool activate)
{
    const auto previous_dpi = dpi;
    const auto monitor_dpi = GetDpiForWindow(overlay);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    RECT anchor;
    if (!monitor_dpi || !GetWindowRect(overlay, &anchor) ||
        !GetMonitorInfoW(MonitorFromWindow(overlay, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return;
    const int gap = MulDiv(8, static_cast<int>(monitor_dpi), 96);
    const LONG above = (std::min)(monitor.rcWork.bottom, anchor.top - gap);
    const LONG below = (std::max)(monitor.rcWork.top, anchor.bottom + gap);
    const bool open_above = above - monitor.rcWork.top >= monitor.rcWork.bottom - below;
    const LONG available_height = open_above ? above - monitor.rcWork.top : monitor.rcWork.bottom - below;
    const LONG available_width = monitor.rcWork.right - monitor.rcWork.left;
    const LONG fit_dpi = (std::min)(available_height * 96 / panel_height,
                                   available_width * 96 / panel_width);
    dpi = (std::min)(monitor_dpi, static_cast<UINT>((std::max)(1L, fit_dpi)));
    const int width = scaled(panel_width), height = scaled(panel_height);
    LONG x = (std::max)(monitor.rcWork.left, (std::min)(anchor.left + scaled(5), monitor.rcWork.right - width));
    LONG y = open_above ? (std::max)(monitor.rcWork.top, above - height)
                        : (std::min)(monitor.rcWork.bottom - height, below);
    if (y < monitor.rcWork.top) y = monitor.rcWork.top;
    const bool hidden = !IsWindowVisible(panel);
    const RECT bounds{x, y, x + width, y + height};
    if (hidden || !EqualRect(&panel_bounds, &bounds) || previous_dpi != dpi) {
        panel_bounds = bounds;
        SetWindowPos(panel, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
        if (hidden) {
            paint_panel(panel);
            SetWindowPos(panel, nullptr, 0, 0, 0, 0,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        } else {
            InvalidateRect(panel, nullptr, FALSE);
        }
    }
    if (activate) {
        SetForegroundWindow(panel);
        SetFocus(panel);
    }
}

void refresh_if_due(HWND overlay, ULONGLONG now)
{
    if (latest.local_day && latest.local_day != usage_local_day()) {
        latest = UsageSnapshot{};
        last_request = 0;
        if (panel)
            InvalidateRect(panel, nullptr, FALSE);
    }
    if (!waiting && (!last_request || now - last_request >= settings_refresh_seconds() * 1000ULL)) {
        last_request = now;
        waiting = request_usage(overlay, latest);
    }
}

void show(HWND overlay, bool activate)
{
    if (!ensure_panel(overlay))
        return;
    const auto now = GetTickCount64();
    panel_anchor = overlay;
    refresh_if_due(overlay, now);
    if (!IsWindowVisible(panel)) {
        motion_allowed = settings_animations() != FALSE;
        last_live_read = 0;
        liquid_level = {};
        liquid_level.start = liquid_level.destination = .78 * (std::min)(1.0, usage_fraction());
        animation_epoch = now;
        glare_x = 0.25f;
        glare_y = 0.15f;
        std::vector<DWORD>().swap(panel_background);
        if (is_liquid_glass_theme())
            backdrop.capture_screen_behind(MonitorFromWindow(overlay, MONITOR_DEFAULTTONEAREST));
    }
    position_panel(overlay, activate);
    if (!IsWindowVisible(panel))
        return;
    if (!outside_clicks)
        outside_clicks = SetWindowsHookExW(WH_MOUSE_LL, outside_click, GetModuleHandleW(nullptr), 0);
    SetTimer(panel, watch_timer, 125, nullptr);
    update_live(now);
    update_water_level();
    InvalidateRect(panel, nullptr, FALSE);
}

void watch_panel()
{
    if (!IsWindowVisible(panel) || confirming)
        return;
    if (!IsWindowVisible(panel_anchor)) {
        hide_panel();
        return;
    }
    POINT cursor;
    RECT anchor, popup;
    if (!GetCursorPos(&cursor) || !GetWindowRect(panel_anchor, &anchor) || !GetWindowRect(panel, &popup))
        return;
    const auto now = GetTickCount64();
    if (opened_from_menu || PtInRect(&anchor, cursor) || PtInRect(&popup, cursor))
        hover_inside = now;
    if (now - hover_inside > 420) {
        hide_panel();
        return;
    }
    position_panel(panel_anchor, false);
    const bool previously_waiting = waiting;
    refresh_if_due(panel_anchor, now);
    if (waiting != previously_waiting) {
        update_motion();
        InvalidateRect(panel, nullptr, FALSE);
    }
    update_live(now);
}
} // namespace

void usage_prime(HWND overlay)
{
    const auto day = usage_local_day();
    auto restore = [day](const wchar_t *name) {
        SavedTotal saved{};
        DWORD bytes = sizeof(saved);
        if (RegGetValueW(HKEY_CURRENT_USER, usage_key, name, RRF_RT_REG_BINARY,
                         nullptr, &saved, &bytes) == ERROR_SUCCESS && bytes == sizeof(saved) &&
            saved.version == 1 && saved.day == day)
            return UsageSnapshot{saved.received, saved.sent, day, true};
        return UsageSnapshot{};
    };
    latest = restore(usage_value);
    live_total = restore(live_usage_value);
    if (!live_total.available) {
        live_total = latest;
    } else {
        live_total.received = (std::max)(live_total.received, latest.received);
        live_total.sent = (std::max)(live_total.sent, latest.sent);
        live_total.estimated = live_total.received > latest.received || live_total.sent > latest.sent;
    }
    last_live_save = GetTickCount64();
    refresh_if_due(overlay, last_live_save);
}

void usage_persist_today(void)
{
    const auto total = latest_meter_usage();
    if (total.available) {
        const SavedTotal saved{total.received, total.sent, total.local_day, 1};
        RegSetKeyValueW(HKEY_CURRENT_USER, usage_key, live_usage_value, REG_BINARY, &saved, sizeof(saved));
    }
}

UsageSnapshot latest_meter_usage()
{
    const auto day = usage_local_day();
    return live_total.local_day == day ? live_total : UsageSnapshot{};
}

void usage_sample(HWND overlay, ULONGLONG received, ULONGLONG sent)
{
    const auto day = usage_local_day();
    request_usage_archive();
    if (sample_day != day) {
        sample_day = day;
        fallback_received = fallback_sent = 0;
        if (latest.local_day != day)
            live_total = {};
    } else {
        fallback_received += received;
        fallback_sent += sent;
        if (live_total.local_day == day) {
            live_total.received += received;
            live_total.sent += sent;
        }
    }
    refresh_if_due(overlay, GetTickCount64());
    if (!live_total.available && !waiting && (fallback_received || fallback_sent))
        live_total = {fallback_received, fallback_sent, day, true, true};
    live_total.estimated = live_total.available && (!latest.available ||
        live_total.received > latest.received || live_total.sent > latest.sent);
    const auto now = GetTickCount64();
    if (now - last_live_save >= 60000 && live_total.estimated) {
        usage_persist_today();
        last_live_save = now;
    }
    daily_report_usage_changed();
    if (panel && IsWindowVisible(panel)) {
        update_water_level();
        InvalidateRect(panel, nullptr, FALSE);
    }
}

void usage_accept(LPARAM data)
{
    std::unique_ptr<UsageSnapshot> result(reinterpret_cast<UsageSnapshot *>(data));
    waiting = result->provisional;
    if (result->local_day == usage_local_day()) {
        if (result->available || !latest.available || latest.local_day != result->local_day)
            latest = std::move(*result);
        else if (!result->provisional && latest.provisional) {
            latest.provisional = false;
            latest.partial = true;
        }
        if (latest.available && !latest.provisional && !latest.partial) {
            const SavedTotal saved{latest.received, latest.sent, latest.local_day, 1};
            RegSetKeyValueW(HKEY_CURRENT_USER, usage_key, usage_value, REG_BINARY, &saved, sizeof(saved));
        }
        if (latest.available) {
            const auto received = live_total.local_day == latest.local_day ? live_total.received : 0;
            const auto sent = live_total.local_day == latest.local_day ? live_total.sent : 0;
            live_total = latest;
            live_total.received = (std::max)(received, latest.received);
            live_total.sent = (std::max)(sent, latest.sent);
            live_total.estimated = live_total.received > latest.received || live_total.sent > latest.sent;
        }
        daily_report_usage_changed();
    }
    if (panel && IsWindowVisible(panel)) {
        update_water_level();
        InvalidateRect(panel, nullptr, FALSE);
    }
}

void usage_hover(HWND overlay)
{
    if (confirming || (panel && IsWindowVisible(panel)) || !IsWindowVisible(overlay))
        return;
    POINT cursor;
    RECT bounds;
    if (GetCursorPos(&cursor) && GetWindowRect(overlay, &bounds) && PtInRect(&bounds, cursor)) {
        hover_inside = GetTickCount64();
        show(overlay, false);
    }
}

void usage_show(HWND overlay)
{
    if (!IsWindowVisible(overlay))
        return;
    opened_from_menu = true;
    hover_inside = GetTickCount64();
    show(overlay, true);
}

void usage_dismiss(void)
{
    if (!confirming)
        hide_panel();
}

ULONGLONG usage_current_limit(void)
{
    const auto custom = settings_daily_limit();
    return custom ? custom : default_daily_bytes;
}

void usage_limit_changed(void)
{
    if (panel && IsWindowVisible(panel)) {
        update_water_level();
        InvalidateRect(panel, nullptr, FALSE);
    }
}

void usage_theme_changed(void)
{
    motion_allowed = settings_animations() != FALSE;
    update_motion();
    if (panel && IsWindowVisible(panel))
        InvalidateRect(panel, nullptr, FALSE);
}

void usage_close(HWND overlay)
{
    usage_persist_today();
    hide_panel();
    discard_usage_request();
    MSG result;
    while (PeekMessageW(&result, overlay, NETMETER_USAGE_READY, NETMETER_USAGE_READY, PM_REMOVE))
        delete reinterpret_cast<UsageSnapshot *>(result.lParam);
    close_panel_text();
    close_live_apps();
    if (live_setup)
        CloseHandle(live_setup);
    logos.clear();
    if (panel) {
        DestroyWindow(panel);
        panel = nullptr;
    }
    if (graphics_token)
        GdiplusShutdown(graphics_token);
    if (shell_initialized)
        CoUninitialize();
}

void usage_set_hotspot(BOOL active, ULONGLONG received, ULONGLONG sent)
{
    if (hotspot_active == active && hotspot_received == received && hotspot_sent == sent)
        return;
    hotspot_active = active;
    hotspot_received = received;
    hotspot_sent = sent;
    if (panel && IsWindowVisible(panel))
        InvalidateRect(panel, nullptr, FALSE);
}
