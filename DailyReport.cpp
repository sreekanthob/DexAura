#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <memory>
#include <numeric>
#include <string>
#include <unordered_map>
#include <vector>
#include "ReportIcons.h"
#include "Activity.h"
#include "DailyReport.h"
#include "SpringMotion.h"
#include "Theme.h"
#include "UsageData.h"
#include "PeakSpeed.h"
#include "AppQuota.h"
#include "TaskbarSettings.h"
#include "ModernTaskbar.h"
#include "LiquidGlass.h"
#include "DesktopGlass.h"
#include "SettingsResources.h"
#include "Customization.h"

namespace {
using Microsoft::WRL::ComPtr;
using D2D1::RectF;
using Rect = D2D1_RECT_F;

enum class NavSection { Dashboard, Taskbar, Terminal, Pointer, Fonts, Settings };
enum class StudioDrag { None, Hue, Opacity };

constexpr float sidebar_width = 190.f;
constexpr wchar_t window_class[] = L"NetMeter.DailyReport";
constexpr ULONGLONG second = 10000000, hour = 3600 * second;
constexpr int week_length = 7;
constexpr const wchar_t *period_names[]{L"Day", L"Week", L"Month"};
constexpr const wchar_t *columns[]{L"Application", L"Download", L"Upload", L"Total data", L"Time in app"};
constexpr float row_height = 40;
constexpr float title_height = 35;
constexpr UINT_PTR tabs_timer = 2;
constexpr UINT_PTR setup_timer = 3;
constexpr UINT_PTR studio_preview_timer = 4;
constexpr UINT_PTR glass_timer = 5;
constexpr int theme_button = 4;
constexpr int search_id = 51;
constexpr float card_radius = 15;
constexpr wchar_t dash[] = L"\u2014";

struct View {
    DailyAppsSnapshot network;
    ULONGLONG last_request = 0;
    bool loading = false;
    unsigned request_id = 0;
};
struct AppRow {
    AppUsage app;
    ULONGLONG ticks = 0;
    std::wstring key;
    std::array<std::wstring, 4> stats;
    std::wstring limit;
    bool indented = false;
    std::vector<AppRow> children;
};
struct ScreenBin {
    ULONGLONG measured = 0, estimated = 0;
    bool available = false;
};
struct AppIcon {
    ReportIconPixels pixels;
    ComPtr<ID2D1Bitmap> image;
};

HWND report, search_edit;
HFONT search_font;
std::wstring app_query;
UINT dpi = 96;
bool com_initialized;
int period, sort_column = 3, first_row;
bool ascending;
D2D1_POINT_2F mouse{-1, -1};
D2D1_POINT_2F last_glare_mouse{-1, -1};
bool tracking_mouse;
bool animate_tabs = true;
int caption_press;
bool palette_menu;
unsigned theme_focus;
DWORD visible_day;
DWORD selected_end, custom_start, oldest_day, oldest_checked_day;
unsigned request_serial;
View historic_view;
std::deque<View> history_cache;
std::vector<DWORD> activity_dates;
std::array<View, 3> views;
std::unordered_map<DWORD, DayActivity> past_days;
std::vector<AppRow> apps;
std::vector<const AppRow *> rows;
std::unordered_map<std::wstring, bool> expanded;
std::shared_ptr<const AppParents> app_parents;
int wheel_remainder;
ULONGLONG last_scroll;
bool have_frame;
bool window_drag;
std::unique_ptr<ReportIconLoader> icon_loader;
std::vector<ScreenBin> screen_bins;
ULONGLONG screen_ticks, foreground_ticks;
int days_with_screen, days_with_apps;
bool has_estimates;
QuotaSettings quotas;
QuotaTraffic quota_status;
bool quota_ready;
HANDLE quota_setup;
ULONGLONG quota_setup_deadline;
ComPtr<ID2D1Factory> graphics;
ComPtr<IDWriteFactory> fonts;
ComPtr<ID2D1Bitmap> brand_wordmark;
SpringMotion tab_motion;
HDC surface_dc;
HBITMAP surface_bitmap;
HGDIOBJ surface_previous;
DWORD *surface_pixels;
SIZE surface_size{};
SIZE region_size{};
int region_radius;
ComPtr<ID2D1DCRenderTarget> target;
ComPtr<ID2D1SolidColorBrush> brush;
ComPtr<IDWriteInlineObject> ellipsis;
std::unordered_map<unsigned, ComPtr<IDWriteTextFormat>> formats;
std::unordered_map<std::wstring, AppIcon> icons;

// Navigation & Taskbar Studio state
NavSection active_section = NavSection::Dashboard;
float settings_scroll_y = 0.f;
std::wstring settings_status;
constexpr UINT_PTR nav_tip_timer = 6;
int nav_hover = -1;
bool nav_tip = false;
TaskbarConfig studio_taskbar{};
bool studio_loaded = false;
bool studio_widgets_external = false;
std::wstring studio_status_text;
constexpr wchar_t material_pending[] = L"Applying the taskbar material…";
constexpr wchar_t restore_pending[] = L"Restoring the Windows taskbar…";
float studio_hue = 220.f;
float studio_sat = 0.55f;
float studio_val = 0.20f;
float studio_scroll_y = 0.f;
float studio_max_scroll = 0.f;
StudioDrag studio_drag = StudioDrag::None;

// Liquid Glass & Wallpaper caches
LiquidGlassBackdrop report_backdrop;
std::unique_ptr<DesktopGlass> desktop_glass;
DesktopGlassFrame desktop_frame;
bool desktop_glass_paused;
ULONGLONG last_glass_request = 0;
LiquidGlassBackdrop preview_wallpaper;
std::vector<DWORD> glass_canvas_cache;
SIZE glass_cache_size{};
POINT glass_cache_pos{};
unsigned glass_cache_theme = ~0u;
bool glass_cache_zoomed = false;
bool glass_cache_had_backdrop = false;

ComPtr<ID2D1Bitmap> preview_wp_bmp;
std::vector<DWORD> preview_wp_pixels;
int preview_wp_w = 0, preview_wp_h = 0;
UINT preview_wp_dpi = 0;
HMONITOR preview_wp_mon = nullptr;

ComPtr<ID2D1Bitmap> preview_tb_bmp;
int preview_tb_w = 0, preview_tb_h = 0;
int preview_tb_mode = -1;
unsigned preview_tb_rgb = 0;
unsigned preview_tb_alpha = 0;
UINT preview_tb_dpi = 0;
ComPtr<ID2D1Bitmap> captured_bar;
ULONGLONG captured_at;
HMONITOR preview_tb_mon = nullptr;

struct Layout {
    Rect tabs, metrics[3], network, screen, apps, headings, list;
    float stops[7], row_count;
    float width, height;
};

struct StudioLayout {
    float width = 0.f, height = 0.f;
    float left = 0.f, right = 0.f, content_w = 0.f;
    bool stacked = false;
    Rect viewport{};
    Rect title_rect{}, subtitle_rect{};
    Rect scope_bar{};
    std::array<Rect, 6> scope_btns{};
    Rect preview_card{}, tb_rect{};
    Rect style_card{};
    std::array<Rect, 6> style_btns{};
    Rect capture_btn{}, show_line_btn{}, show_peek_btn{};
    Rect color_card{};
    std::array<Rect, 8> swatch_btns{};
    Rect hue_track{}, hue_hit{};
    Rect opacity_track{}, opacity_hit{};
    Rect pos_card{};
    std::array<Rect, 2> align_btns{};
    std::array<Rect, 2> autohide_btns{};
    std::array<Rect, 3> search_btns{};
    Rect taskview_btn{}, widgets_btn{};
    Rect meter_card{};
    std::array<Rect, 3> meter_pos_btns{};
    std::array<Rect, 2> meter_graph_btns{};
    std::array<Rect, 3> meter_weight_btns{};
    Rect action_card{}, apply_btn{}, reset_btn{}, status_rect{};
    float content_bottom = 0.f;
};

struct SwatchPreset {
    unsigned rgb;
    const wchar_t *name;
};
constexpr SwatchPreset studio_swatches[]{
    {0x101624u, L"Obsidian"},
    {0x050a12u, L"Crystal"},
    {0x101a35u, L"Midnight"},
    {0x084c61u, L"Cyan"},
    {0x2a1440u, L"Violet"},
    {0x0d3d2eu, L"Emerald"},
    {0x451220u, L"Crimson"},
    {0xdce4f0u, L"Light Frost"}
};

struct StyleModeDef {
    int mode;
    const wchar_t *name;
    const wchar_t *sub;
};
constexpr StyleModeDef studio_modes[]{
    {TB_MODE_CLEAR, L"Clear / Transparent", L"Crystal clear"},
    {TB_MODE_LIQUID_GLASS, L"Liquid Glass", L"Blur and refractive rim"},
    {TB_MODE_ACRYLIC, L"Acrylic", L"Frosted texture"},
    {TB_MODE_BLUR, L"Blur", L"Gaussian blur"},
    {TB_MODE_OPAQUE, L"Opaque", L"Solid custom fill"},
    {TB_MODE_NORMAL, L"System Default", L"Windows native"}
};

struct ScopeTabDef {
    int scope;
    const wchar_t *label;
};
constexpr ScopeTabDef studio_scopes[]{
    {TB_SCOPE_ALL, L"All States"},
    {TB_SCOPE_DESKTOP, L"Desktop"},
    {TB_SCOPE_VISIBLE, L"Visible"},
    {TB_SCOPE_MAXIMIZED, L"Maximized"},
    {TB_SCOPE_START, L"Start"},
    {TB_SCOPE_SEARCH, L"Search"}
};

constexpr const wchar_t *nav_labels[]{L"Dashboard", L"Taskbar", L"Terminal", L"Mouse Pointer", L"Fonts", L"Settings"};
constexpr const wchar_t *nav_tips[]{L"Traffic and activity history", L"Windows taskbar appearance", L"Windows Terminal profiles",
    L"System cursor schemes", L"Windows font library", L"DexAura preferences"};
Rect nav_bounds(int index)
{
    const float top = 58.f + index * 41.f;
    return RectF(14.f, top, sidebar_width - 14.f, top + 35.f);
}
Rect logo_bounds() { return RectF(14.f, 9.f, sidebar_width - 14.f, 46.f); }

float dip(int pixels) { return static_cast<float>(pixels) * 96 / dpi; }
int px(float value) { return static_cast<int>(std::lround(value * dpi / 96)); }

bool contains(Rect bounds, D2D1_POINT_2F point)
{
    return point.x >= bounds.left && point.x < bounds.right &&
           point.y >= bounds.top && point.y < bounds.bottom;
}

int nav_at(D2D1_POINT_2F point)
{
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(nav_labels)); ++i)
        if (contains(nav_bounds(i), point)) return i;
    return -1;
}

bool is_light_rgb(unsigned rgb)
{
    const unsigned r = (rgb >> 16) & 0xffu;
    const unsigned g = (rgb >> 8) & 0xffu;
    const unsigned b = rgb & 0xffu;
    return (54u * r + 183u * g + 19u * b) >= 138u * 256u;
}

void rgb_to_hsv(unsigned rgb, float &h, float &s, float &v)
{
    const float r = static_cast<float>((rgb >> 16) & 0xffu) / 255.f;
    const float g = static_cast<float>((rgb >> 8) & 0xffu) / 255.f;
    const float b = static_cast<float>(rgb & 0xffu) / 255.f;
    const float mx = (std::max)(r, (std::max)(g, b));
    const float mn = (std::min)(r, (std::min)(g, b));
    const float delta = mx - mn;
    v = mx;
    s = mx > 0.0001f ? delta / mx : 0.f;
    if (delta < 0.0001f) {
        return;
    }
    if (mx == r)
        h = 60.f * std::fmod((g - b) / delta, 6.f);
    else if (mx == g)
        h = 60.f * ((b - r) / delta + 2.f);
    else
        h = 60.f * ((r - g) / delta + 4.f);
    if (h < 0.f)
        h += 360.f;
}

unsigned hsv_to_rgb(float h, float s, float v)
{
    h = std::fmod(h, 360.f);
    if (h < 0.f)
        h += 360.f;
    s = std::clamp(s, 0.f, 1.f);
    v = std::clamp(v, 0.f, 1.f);
    const float c = v * s;
    const float x = c * (1.f - std::fabs(std::fmod(h / 60.f, 2.f) - 1.f));
    const float m = v - c;
    float r = 0.f, g = 0.f, b = 0.f;
    if (h < 60.f) { r = c; g = x; }
    else if (h < 120.f) { r = x; g = c; }
    else if (h < 180.f) { g = c; b = x; }
    else if (h < 240.f) { g = x; b = c; }
    else if (h < 300.f) { r = x; b = c; }
    else { r = c; b = x; }
    const unsigned ru = static_cast<unsigned>(std::lround((r + m) * 255.f)) & 0xffu;
    const unsigned gu = static_cast<unsigned>(std::lround((g + m) * 255.f)) & 0xffu;
    const unsigned bu = static_cast<unsigned>(std::lround((b + m) * 255.f)) & 0xffu;
    return (ru << 16) | (gu << 8) | bu;
}

void sync_hsv_from_rgb(unsigned rgb)
{
    rgb_to_hsv(rgb, studio_hue, studio_sat, studio_val);
}

void notify_taskbar_overlay()
{
    if (HWND overlay = FindWindowW(L"NetMeter.TaskbarOverlay", nullptr))
        PostMessageW(overlay, WM_SETTINGCHANGE, 0, 0);
}

void apply_dwm_rounded_corners(HWND window, bool maximized)
{
    const DWORD pref = maximized ? 1u /*DWMWCP_DONOTROUND*/ : 2u /*DWMWCP_ROUND*/;
    DwmSetWindowAttribute(window, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &pref, sizeof(pref));
}

Layout layout(float width, float height)
{
    const float left_offset = sidebar_width;
    const float edge = (width - left_offset) >= 800 ? 28.f : 18.f;
    const float left = left_offset + edge;
    const float right = width - edge;
    const float gap = 14, metric_width = right - left - 2 * gap;
    const float transfer_width = metric_width * .47f;
    const float card_width = (metric_width - transfer_width) / 2;
    const float chart_width = (right - left - gap) / 2;
    const float chart_bottom = (std::min)(height - 147, height >= 725 ? 450.0f : 426.0f);
    Layout result{};
    result.width = width;
    result.height = height;
    result.tabs = RectF(right - 248, 48, right, 88);
    result.metrics[0] = RectF(left, 124, left + transfer_width, 226);
    result.metrics[1] = RectF(result.metrics[0].right + gap, 124, right - card_width - gap, 226);
    result.metrics[2] = RectF(right - card_width, 124, right, 226);
    result.network = RectF(left, 240, left + chart_width, chart_bottom);
    result.screen = RectF(right - chart_width, 240, right, chart_bottom);
    result.apps = RectF(left, chart_bottom + 14, right, height - 33);
    result.headings = RectF(left + 11, result.apps.top + 38, right - 12, result.apps.top + 66);
    result.list = RectF(left + 11, result.headings.bottom, right - 12, result.apps.bottom - 5);
    const float inner = result.list.right - result.list.left;
    result.stops[0] = result.list.left + 11;
    const float stats = inner - 112;
    result.stops[1] = result.list.left + .34f * stats;
    result.stops[2] = result.list.left + .51f * stats;
    result.stops[3] = result.list.left + .66f * stats;
    result.stops[4] = result.list.left + .83f * stats;
    result.stops[5] = result.list.left + stats;
    result.stops[6] = result.list.right - 9;
    result.row_count = (std::max)(1.0f, (result.list.bottom - result.list.top) / row_height);
    return result;
}

Layout client_layout()
{
    RECT area{};
    GetClientRect(report, &area);
    return layout(dip(area.right), dip(area.bottom));
}

StudioLayout studio_layout(float width, float height, float scroll_offset)
{
    StudioLayout sl{};
    sl.width = width;
    sl.height = height;
    const float avail = width - sidebar_width;
    const float edge = avail >= 800.f ? 28.f : 18.f;
    sl.left = sidebar_width + edge;
    sl.right = width - edge;
    sl.content_w = (std::max)(300.f, sl.right - sl.left);
    sl.stacked = sl.content_w < 680.f;
    sl.viewport = RectF(sidebar_width + 1.f, title_height + 7.f, width - 2.f, height - 6.f);

    const float s = scroll_offset;
    const float header_y = 43.f - s;
    const float scope_w = sl.stacked ? 306.f : 344.f;
    sl.title_rect = RectF(sl.left, header_y, sl.right - scope_w - 10.f, header_y + 34.f);
    sl.scope_bar = RectF(sl.right - scope_w, header_y + 2.f, sl.right, header_y + 32.f);
    {
        const float pad = 3.f;
        const float weights[]{1.05f, 1.0f, 0.98f, 1.24f, 0.75f, 0.90f};
        const float total_wt = 5.92f;
        const float inner_w = (sl.scope_bar.right - sl.scope_bar.left) - 2.f * pad - 5.f * 3.f;
        float cx = sl.scope_bar.left + pad;
        for (size_t i = 0; i < sl.scope_btns.size(); ++i) {
            const float bw = inner_w * (weights[i] / total_wt);
            sl.scope_btns[i] = RectF(cx, sl.scope_bar.top + pad, cx + bw, sl.scope_bar.bottom - pad);
            cx += bw + 3.f;
        }
    }
    sl.subtitle_rect = RectF(sl.left + 1.f, header_y + 35.f, sl.right, header_y + 55.f);

    // Live Interactive Preview Card (142 DIPs)
    const float preview_y = 104.f - s;
    sl.preview_card = RectF(sl.left, preview_y, sl.right, preview_y + 142.f);
    sl.tb_rect = RectF(sl.preview_card.left + 14.f, sl.preview_card.bottom - 52.f,
                       sl.preview_card.right - 14.f, sl.preview_card.bottom - 10.f);

    sl.capture_btn = RectF(sl.preview_card.right - 135.f, sl.preview_card.top + 4.f,
                          sl.preview_card.right - 14.f, sl.preview_card.top + 25.f);

    const float gap = 12.f;
    const float col_w = sl.stacked ? sl.content_w : (sl.content_w - gap) * 0.5f;

    // Row 1: Style & Glass + Color Tint & Opacity (height 204 DIPs)
    const float r1_y = 258.f - s;
    const float r1_h = 204.f;
    sl.style_card = RectF(sl.left, r1_y, sl.left + col_w, r1_y + r1_h);
    {
        const float pad = 16.f;
        const float bw = (sl.style_card.right - sl.style_card.left - 2.f * pad - 16.f) / 3.f;
        for (int i = 0; i < 6; ++i) {
            const int row = i / 3;
            const int col = i % 3;
            const float bx = sl.style_card.left + pad + col * (bw + 8.f);
            const float by = sl.style_card.top + 38.f + row * 54.f;
            sl.style_btns[static_cast<size_t>(i)] = RectF(bx, by, bx + bw, by + 46.f);
        }
        const float tw = (sl.style_card.right - sl.style_card.left - 2.f * pad - 10.f) * 0.5f;
        const float ty = sl.style_card.top + 150.f;
        sl.show_line_btn = RectF(sl.style_card.left + pad, ty, sl.style_card.left + pad + tw, ty + 38.f);
        sl.show_peek_btn = RectF(sl.show_line_btn.right + 10.f, ty, sl.style_card.right - pad, ty + 38.f);
    }

    const float r1_right_y = sl.stacked ? (r1_y + r1_h + gap) : r1_y;
    const float r1_right_x = sl.stacked ? sl.left : (sl.left + col_w + gap);
    sl.color_card = RectF(r1_right_x, r1_right_y, r1_right_x + col_w, r1_right_y + r1_h);
    {
        const float pad = 16.f;
        const float sw = (sl.color_card.right - sl.color_card.left - 2.f * pad - 24.f) / 4.f;
        for (int i = 0; i < 8; ++i) {
            const int row = i / 4;
            const int col = i % 4;
            const float sx = sl.color_card.left + pad + col * (sw + 8.f);
            const float sy = sl.color_card.top + 38.f + row * 31.f;
            sl.swatch_btns[static_cast<size_t>(i)] = RectF(sx, sy, sx + sw, sy + 26.f);
        }
        const float track_l = sl.color_card.left + pad;
        const float track_r = sl.color_card.right - pad;
        sl.hue_track = RectF(track_l, sl.color_card.top + 126.f, track_r, sl.color_card.top + 138.f);
        sl.hue_hit = RectF(track_l - 6.f, sl.hue_track.top - 8.f, track_r + 6.f, sl.hue_track.bottom + 8.f);
        sl.opacity_track = RectF(track_l, sl.color_card.top + 172.f, track_r, sl.color_card.top + 184.f);
        sl.opacity_hit = RectF(track_l - 6.f, sl.opacity_track.top - 8.f, track_r + 6.f, sl.opacity_track.bottom + 8.f);
    }

    // Row 2: Position & Windows Taskbar + DexAura Taskbar Widget (height 194 DIPs)
    const float r2_y = (sl.stacked ? sl.color_card.bottom : sl.style_card.bottom) + gap;
    const float r2_h = 194.f;
    sl.pos_card = RectF(sl.left, r2_y, sl.left + col_w, r2_y + r2_h);
    {
        const float pad = 16.f;
        const float lbl_w = 68.f;
        const float ctl_l = sl.pos_card.left + pad + lbl_w;
        const float ctl_r = sl.pos_card.right - pad;
        const float ctl_w = (std::max)(120.f, ctl_r - ctl_l);
        const auto row_rect = [&](int idx) {
            const float ry = sl.pos_card.top + 38.f + idx * 36.f;
            return RectF(ctl_l, ry, ctl_r, ry + 28.f);
        };
        const Rect r0 = row_rect(0);
        const float w2 = (ctl_w - 8.f) * 0.5f;
        sl.align_btns[0] = RectF(r0.left, r0.top, r0.left + w2, r0.bottom);
        sl.align_btns[1] = RectF(r0.left + w2 + 8.f, r0.top, r0.right, r0.bottom);

        const Rect r1 = row_rect(1);
        sl.autohide_btns[0] = RectF(r1.left, r1.top, r1.left + w2, r1.bottom);
        sl.autohide_btns[1] = RectF(r1.left + w2 + 8.f, r1.top, r1.right, r1.bottom);

        const Rect r2 = row_rect(2);
        const float w3 = (ctl_w - 16.f) / 3.f;
        for (int i = 0; i < 3; ++i)
            sl.search_btns[static_cast<size_t>(i)] = RectF(r2.left + i * (w3 + 8.f), r2.top,
                                                           r2.left + i * (w3 + 8.f) + w3, r2.bottom);

        const Rect r3 = row_rect(3);
        sl.taskview_btn = RectF(r3.left, r3.top, r3.left + w2, r3.bottom);
        sl.widgets_btn = RectF(r3.left + w2 + 8.f, r3.top, r3.right, r3.bottom);
    }

    const float r2_right_y = sl.stacked ? (r2_y + r2_h + gap) : r2_y;
    const float r2_right_x = sl.stacked ? sl.left : (sl.left + col_w + gap);
    sl.meter_card = RectF(r2_right_x, r2_right_y, r2_right_x + col_w, r2_right_y + r2_h);
    {
        const float pad = 16.f;
        const float lbl_w = 82.f;
        const float ctl_l = sl.meter_card.left + pad + lbl_w;
        const float ctl_r = sl.meter_card.right - pad;
        const float ctl_w = (std::max)(120.f, ctl_r - ctl_l);
        const auto row_rect = [&](int idx) {
            const float ry = sl.meter_card.top + 42.f + idx * 46.f;
            return RectF(ctl_l, ry, ctl_r, ry + 32.f);
        };
        const Rect r0 = row_rect(0);
        const float w3 = (ctl_w - 12.f) / 3.f;
        for (int i = 0; i < 3; ++i)
            sl.meter_pos_btns[static_cast<size_t>(i)] = RectF(r0.left + i * (w3 + 6.f), r0.top,
                                                              r0.left + i * (w3 + 6.f) + w3, r0.bottom);

        const Rect r1 = row_rect(1);
        const float w2 = (ctl_w - 8.f) * 0.5f;
        sl.meter_graph_btns[0] = RectF(r1.left, r1.top, r1.left + w2, r1.bottom);
        sl.meter_graph_btns[1] = RectF(r1.left + w2 + 8.f, r1.top, r1.right, r1.bottom);

        const Rect r2 = row_rect(2);
        for (int i = 0; i < 3; ++i)
            sl.meter_weight_btns[static_cast<size_t>(i)] = RectF(r2.left + i * (w3 + 6.f), r2.top,
                                                                 r2.left + i * (w3 + 6.f) + w3, r2.bottom);
    }

    // Bottom Action Card
    const float act_y = sl.meter_card.bottom + gap;
    const float act_h = sl.stacked ? 78.f : 56.f;
    sl.action_card = RectF(sl.left, act_y, sl.right, act_y + act_h);
    const float apply_w = sl.stacked ? 162.f : 176.f;
    const float reset_w = sl.stacked ? 84.f : 96.f;
    sl.apply_btn = RectF(sl.action_card.left + 14.f, sl.action_card.top + 10.f,
                         sl.action_card.left + 14.f + apply_w, sl.action_card.top + 46.f);
    sl.reset_btn = RectF(sl.apply_btn.right + 10.f, sl.action_card.top + 10.f,
                         sl.apply_btn.right + 10.f + reset_w, sl.action_card.top + 46.f);
    if (sl.stacked) {
        sl.status_rect = RectF(sl.action_card.left + 14.f, sl.apply_btn.bottom + 4.f,
                               sl.action_card.right - 14.f, sl.action_card.bottom - 4.f);
    } else {
        sl.status_rect = RectF(sl.reset_btn.right + 14.f, sl.action_card.top + 4.f,
                               sl.action_card.right - 14.f, sl.action_card.bottom - 4.f);
    }
    sl.content_bottom = sl.action_card.bottom + s + 18.f;
    return sl;
}

StudioLayout studio_layout_clamped(float width, float height)
{
    const StudioLayout probe = studio_layout(width, height, 0.f);
    studio_max_scroll = (std::max)(0.f, probe.content_bottom - height);
    studio_scroll_y = std::clamp(studio_scroll_y, 0.f, studio_max_scroll);
    return studio_layout(width, height, studio_scroll_y);
}

StudioLayout client_studio_layout()
{
    RECT area{};
    GetClientRect(report, &area);
    return studio_layout_clamped(dip(area.right), dip(area.bottom));
}

RECT list_damage(const Layout &area)
{
    return {px(area.apps.left + 5), px(area.list.top), px(area.apps.right - 3), px(area.list.bottom)};
}

void invalidate_list(HWND window, const Layout &area)
{
    const auto damage = list_damage(area);
    InvalidateRect(window, &damage, FALSE);
}

DWORD range_end()
{
    return selected_end ? selected_end : usage_local_day();
}

DWORD range_start()
{
    if (custom_start)
        return custom_start;
    const auto end = range_end();
    if (period == 2)
        return (std::max)(oldest_day, end / 100 * 100 + 1);
    if (period == 1)
        return (std::max)(oldest_day, usage_day_number(usage_calendar_date(end, 1 - week_length)));
    return end;
}

int range_days()
{
    return 1 + usage_calendar_distance(range_end(), range_start());
}

int days_per_bin(int days)
{
    return (days + 29) / 30;
}

bool historical_selection()
{
    return selected_end || custom_start;
}

View &selected_view()
{
    return historical_selection() ? historic_view : views[period];
}

void refresh_history_bounds()
{
    const auto day = usage_local_day();
    if (oldest_checked_day == day)
        return;
    oldest_checked_day = day;
    activity_dates = activity_recorded_days();
    oldest_day = oldest_network_usage_day();
    if (!activity_dates.empty() && activity_dates.front())
        oldest_day = (std::min)(activity_dates.front(), oldest_day);
    past_days.clear();
}

std::wstring date_text(DWORD day, const wchar_t *pattern)
{
    const auto date = usage_calendar_date(day);
    wchar_t value[96]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &date, pattern, value, ARRAYSIZE(value), nullptr);
    return value;
}

std::array<Rect, 4> history_buttons(const Layout &area)
{
    const float right = area.tabs.right;
    return {RectF(right - 224, 93, right - 189, 119), RectF(right - 184, 93, right - 149, 119),
            RectF(right - 144, 93, right - 62, 119), RectF(right - 57, 93, right, 119)};
}

bool can_step_earlier()
{
    if (custom_start || period == 2)
        return range_start() > oldest_day;
    return range_end() > oldest_day;
}

std::wstring bytes_text(ULONGLONG bytes)
{
    const wchar_t *units[]{L"B", L"KB", L"MB", L"GB", L"TB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    while (value >= 999.95 && unit + 1 < ARRAYSIZE(units)) {
        value /= 1000;
        ++unit;
    }
    const int precision = unit == 0 ? 0 : value < 10 ? 2 : value < 100 ? 1 : 0;
    wchar_t output[48]{};
    swprintf(output, ARRAYSIZE(output), L"%.*f %ls", precision, value, units[unit]);
    return output;
}

ULONGLONG estimated_ticks(const DayActivity &day)
{
    return std::accumulate(day.estimated.begin(), day.estimated.end(), 0ULL);
}

void limit_scroll(const Layout &area)
{
    const int shown = static_cast<int>(area.row_count);
    first_row = (std::clamp)(first_row, 0, (std::max)(0, static_cast<int>(rows.size()) - shown));
}

bool matches_search(const AppRow &row)
{
    return app_identity_key(row.app.name).find(app_query) != std::wstring::npos ||
           app_identity_key(row.app.path.substr(row.app.path.find_last_of(L'\\') + 1)).find(app_query) != std::wstring::npos;
}

void flatten_rows()
{
    rows.clear();
    for (const auto &app : apps) {
        const bool main_match = app_query.empty() || matches_search(app);
        if (!main_match && std::none_of(app.children.begin(), app.children.end(), matches_search))
            continue;
        rows.push_back(&app);
        if (!app.children.empty() && (!app_query.empty() || expanded.count(app.key)))
            for (const auto &child : app.children)
                if (main_match || matches_search(child))
                    rows.push_back(&child);
    }
    limit_scroll(client_layout());
}

bool compare_rows(const AppRow &left, const AppRow &right)
{
    int order;
    if (!sort_column) {
        order = _wcsicmp(left.app.name.c_str(), right.app.name.c_str());
    } else {
        const auto value = [](const AppRow &row) {
            switch (sort_column) {
            case 1: return row.app.received;
            case 2: return row.app.sent;
            case 4: return row.ticks;
            default: return row.app.received + row.app.sent;
            }
        };
        const auto a = value(left), b = value(right);
        order = a < b ? -1 : a > b ? 1 : 0;
    }
    if (order)
        return ascending ? order < 0 : order > 0;
    if (sort_column == 3 && left.ticks != right.ticks)
        return left.ticks > right.ticks;
    const auto name = _wcsicmp(left.app.name.c_str(), right.app.name.c_str());
    return name ? name < 0 : left.key < right.key;
}

void sort_rows()
{
    std::sort(apps.begin(), apps.end(), compare_rows);
    for (auto &app : apps)
        std::sort(app.children.begin(), app.children.end(), compare_rows);
    flatten_rows();
}

std::wstring quota_text(const AppUsage &app);

void format_row(AppRow &row)
{
    const auto total = row.app.received + row.app.sent;
    row.stats = {total ? bytes_text(row.app.received) : dash,
                 total ? bytes_text(row.app.sent) : dash, total ? bytes_text(total) : dash,
                 row.ticks ? format_activity_time(row.ticks / second) : dash};
    if (row.children.empty() && app_quota_supported(row.app))
        row.limit = quota_text(row.app);
}

void group_rows(std::unordered_map<std::wstring, AppRow> &source)
{
    const auto scroll_key = first_row > 0 && first_row < static_cast<int>(rows.size()) ? rows[first_row]->key : L"";
    rows.clear();
    apps.clear();
    apps.reserve(source.size());
    std::unordered_map<std::wstring, AppRow> groups;
    if (app_parents) {
        for (auto &[key, row] : source) {
            const auto found = app_parents->find(key);
            if (found == app_parents->end())
                continue;
            row.key = key;
            const auto parent_key = app_identity_key(found->second.identity);
            auto &group = groups[parent_key];
            if (group.app.identity.empty()) {
                group.key = parent_key;
                group.app = found->second;
            }
            group.children.push_back(std::move(row));
            row.app.identity.clear();
        }
        for (auto &[key, group] : groups) {
            const auto parent = source.find(key);
            if (parent != source.end() && !parent->second.app.identity.empty()) {
                auto &row = parent->second;
                row.key = key;
                row.app.name = group.app.name;
                group.children.push_back(std::move(row));
                row.app.identity.clear();
            }
            for (auto &child : group.children) {
                child.indented = true;
                group.app.received += child.app.received;
                group.app.sent += child.app.sent;
                group.ticks += child.ticks;
                format_row(child);
            }
            format_row(group);
            apps.push_back(std::move(group));
        }
    }
    for (auto &[key, row] : source)
        if (!row.app.identity.empty()) {
            row.key = key;
            format_row(row);
            apps.push_back(std::move(row));
        }
    sort_rows();
    if (!scroll_key.empty()) {
        const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto *row) { return row->key == scroll_key; });
        if (found != rows.end()) {
            first_row = static_cast<int>(found - rows.begin());
            limit_scroll(client_layout());
        }
    }
}

void refresh_activity()
{
    const auto day = usage_local_day();
    visible_day = day;
    refresh_history_bounds();
    const auto start = range_start();
    const auto end = range_end();
    const bool includes_today = end == day;
    quotas = read_app_quotas();
    quota_status = quotas.count ? read_quota_traffic() : QuotaTraffic{};
    quota_ready = quotas.count && app_limits_ready();
    const int days = range_days();
    const int bin_days = days_per_bin(days);
    screen_bins.assign(days == 1 ? 24 : (days + bin_days - 1) / bin_days, {});
    screen_ticks = foreground_ticks = 0;
    days_with_screen = days_with_apps = 0;
    has_estimates = false;
    std::unordered_map<std::wstring, AppRow> merged;
    auto &network = selected_view().network;
    if (network.end_day == end && network.days == days) {
        for (const auto &app : network.apps)
            merged[app_identity_key(app.identity)].app = app;
    }
    for (DWORD i = 0; includes_today && i < quotas.count; ++i) {
        const auto &entry = quotas.entries[i];
        auto &app = merged[app_identity_key(entry.identity)].app;
        if (app.identity.empty()) {
            app.identity = entry.identity;
            app.name = entry.name;
            app.package = entry.package != FALSE;
            if (!app.package)
                app.path = app.identity;
        }
        if (days == 1)
            if (const auto *traffic = find_quota_usage(quota_status, entry.identity)) {
                app.received = (std::max)(app.received, traffic->initial_received + traffic->received);
                app.sent = (std::max)(app.sent, traffic->initial_sent + traffic->sent);
            }
    }
    const auto merge_day = [&](DWORD entry_day, const DayActivity &entry) {
        const int offset = usage_calendar_distance(entry_day, start);
        const auto estimate = (std::min)(estimated_ticks(entry), entry.screen);
        screen_ticks += entry.screen;
        days_with_screen += entry.tracked || entry.has_estimate;
        has_estimates |= entry.has_estimate;
        days_with_apps += entry.tracked;
        if (days == 1) {
            SYSTEMTIME time{};
            GetLocalTime(&time);
            const auto latest_hour = entry_day == day ? static_cast<size_t>(time.wHour) : 23u;
            for (size_t i = 0; i < screen_bins.size(); ++i)
                screen_bins[i] = {entry.measured[i], entry.estimated[i],
                    i <= latest_hour && (entry.measured[i] || entry.estimated[i])};
        } else {
            auto &bin = screen_bins[offset / bin_days];
            bin.measured += entry.screen - estimate;
            bin.estimated += estimate;
            bin.available |= entry.tracked || entry.has_estimate;
        }
        for (const auto &timed : entry.apps) {
            foreground_ticks += timed.ticks;
            if (timed.ticks < second)
                continue;
            auto &row = merged[app_identity_key(timed.app.identity)];
            row.ticks += timed.ticks;
            if (row.app.identity.empty()) {
                row.app = timed.app;
            } else {
                if (row.app.path.empty()) row.app.path = timed.app.path;
                if (row.app.app_id.empty()) row.app.app_id = timed.app.app_id;
            }
        }
    };
    for (auto it = std::lower_bound(activity_dates.begin(), activity_dates.end(), start);
         it != activity_dates.end() && *it <= end && *it < day; ++it) {
        auto [entry, inserted] = past_days.try_emplace(*it);
        if (inserted)
            entry->second = activity_day(*it);
        merge_day(*it, entry->second);
    }
    if (includes_today)
        merge_day(day, activity_day(day));
    group_rows(merged);
    if (report)
        InvalidateRect(report, nullptr, FALSE);
}

void refresh_network()
{
    auto &view = selected_view();
    const auto end = range_end();
    if (!historical_selection() && view.network.end_day && view.network.end_day != end)
        view = {};
    const auto now = GetTickCount64();
    if ((!view.last_request || (end == usage_local_day() && now - view.last_request >= settings_refresh_seconds() * 1000ULL)) &&
        request_daily_apps(report, historical_selection() ? 3 : period, end, range_days(),
                           request_serial + 1, !view.network.available)) {
        view.request_id = ++request_serial;
        view.last_request = now;
        view.loading = true;
    }
}

void leave_historical_view()
{
    cancel_history_request();
    if (historic_view.network.available && !historic_view.loading) {
        history_cache.push_front(std::move(historic_view));
        if (history_cache.size() > 8)
            history_cache.pop_back();
    }
    historic_view = {};
}

void use_cached_history()
{
    if (!historical_selection())
        return;
    const auto end = range_end();
    const auto days = range_days();
    const auto cached = std::find_if(history_cache.begin(), history_cache.end(), [&](const auto &view) {
        return view.network.end_day == end && view.network.days == days;
    });
    if (cached != history_cache.end()) {
        historic_view = std::move(*cached);
        history_cache.erase(cached);
    }
}

void change_range(DWORD end, DWORD from = 0)
{
    if (selected_end == end && custom_start == from)
        return;
    leave_historical_view();
    selected_end = end;
    custom_start = from;
    use_cached_history();
    app_parents = selected_view().network.parents;
    first_row = 0;
    refresh_network();
    refresh_activity();
}

void step_history(int direction)
{
    refresh_history_bounds();
    if (direction < 0 && !can_step_earlier())
        return;
    const auto today = usage_local_day();
    const auto end = range_end();
    if (direction > 0 && end == today)
        return;
    if (!custom_start && period == 2) {
        auto date = usage_calendar_date(range_start() / 100 * 100 + 1);
        if (direction > 0) {
            if (++date.wMonth > 12) {
                date.wMonth = 1;
                ++date.wYear;
            }
            const DWORD next_month = usage_day_number(date);
            if (next_month / 100 == today / 100) {
                change_range(0);
                return;
            }
            if (++date.wMonth > 12) {
                date.wMonth = 1;
                ++date.wYear;
            }
        }
        change_range(usage_day_number(usage_calendar_date(usage_day_number(date), -1)));
        return;
    }
    const int offset = direction * (custom_start ? range_days() : period == 1 ? week_length : 1);
    const auto next = usage_day_number(usage_calendar_date(end, offset));
    const auto first_full_end = custom_start ? (std::min)(today,
        usage_day_number(usage_calendar_date(oldest_day, range_days() - 1))) : oldest_day;
    const auto target = (std::clamp)(next, first_full_end, today);
    const auto start = custom_start ?
        usage_day_number(usage_calendar_date(target, 1 - range_days())) : 0;
    change_range(target == today && !start ? 0 : target, start);
}

struct RangeSelection { DWORD from, to, oldest, today; };

INT_PTR CALLBACK range_dialog(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_INITDIALOG) {
        auto *selection = reinterpret_cast<RangeSelection *>(lparam);
        SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(selection));
        settings_style_dialog(window);
        SYSTEMTIME bounds[]{usage_calendar_date(selection->oldest), usage_calendar_date(selection->today)};
        const UINT ids[]{NETMETER_RANGE_FROM, NETMETER_RANGE_TO};
        const DWORD days[]{selection->from, selection->to};
        for (size_t i = 0; i < ARRAYSIZE(ids); ++i) {
            const auto input = GetDlgItem(window, ids[i]);
            SendMessageW(input, DTM_SETFORMATW, 0, reinterpret_cast<LPARAM>(L"dd MMM yyyy"));
            DateTime_SetRange(input, GDTR_MIN | GDTR_MAX, bounds);
            auto date = usage_calendar_date(days[i]);
            DateTime_SetSystemtime(input, GDT_VALID, &date);
        }
        return TRUE;
    }
    if (message == WM_NOTIFY &&
        reinterpret_cast<const NMHDR *>(lparam)->code == DTN_DROPDOWN) {
        const auto input = reinterpret_cast<const NMHDR *>(lparam)->hwndFrom;
        settings_style_calendar(DateTime_GetMonthCal(input));
        return FALSE;
    }
    if (const auto colors = settings_dialog_colors(message, wparam, lparam))
        return colors;
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(window, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wparam) == IDOK) {
        auto *selection = reinterpret_cast<RangeSelection *>(GetWindowLongPtrW(window, DWLP_USER));
        SYSTEMTIME first{}, last{};
        if (DateTime_GetSystemtime(GetDlgItem(window, NETMETER_RANGE_FROM), &first) != GDT_VALID ||
            DateTime_GetSystemtime(GetDlgItem(window, NETMETER_RANGE_TO), &last) != GDT_VALID ||
            usage_day_number(first) > usage_day_number(last)) {
            SetDlgItemTextW(window, NETMETER_RANGE_STATUS, L"Choose an end date on or after the start date.");
            return TRUE;
        }
        selection->from = usage_day_number(first);
        selection->to = usage_day_number(last);
        EndDialog(window, IDOK);
        return TRUE;
    }
    return FALSE;
}

void choose_range(HWND window)
{
    refresh_history_bounds();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_DATE_CLASSES};
    InitCommonControlsEx(&controls);
    RangeSelection selection{(std::max)(oldest_day, range_start()), range_end(), oldest_day, usage_local_day()};
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(NETMETER_RANGE_DIALOG),
                        window, range_dialog, reinterpret_cast<LPARAM>(&selection)) == IDOK)
        change_range(selection.to, selection.from);
}

void select_period(int index)
{
    if (period == index && !custom_start)
        return;
    if (historical_selection()) {
        leave_historical_view();
        if (selected_end == usage_local_day())
            selected_end = 0;
        custom_start = 0;
    }
    period = index;
    use_cached_history();
    app_parents = selected_view().network.parents;
    const auto now = GetTickCount64();
    tab_motion.retarget(index, now, animate_tabs ? 340 : 0);
    if (tab_motion.active(now))
        SetTimer(report, tabs_timer, 16, nullptr);
    first_row = 0;
    refresh_network();
    refresh_activity();
}

D2D1_COLOR_F color(unsigned rgb, float opacity = 1)
{
    return D2D1::ColorF(rgb, opacity);
}
void pigment(unsigned rgb, float opacity = 1)
{
    brush->SetColor(color(rgb, opacity));
}
void fill(Rect region, unsigned rgb, float radius = 0, float opacity = 1)
{
    pigment(rgb, opacity);
    if (radius)
        target->FillRoundedRectangle(D2D1::RoundedRect(region, radius, radius), brush.Get());
    else
        target->FillRectangle(region, brush.Get());
}
void outline(Rect region, unsigned rgb, float radius, float opacity, float width = 1.f)
{
    pigment(rgb, opacity);
    target->DrawRoundedRectangle(D2D1::RoundedRect(region, radius, radius), brush.Get(), width);
}
void line(float x1, float y1, float x2, float y2, unsigned rgb, float opacity = 1, float stroke = 1.f)
{
    pigment(rgb, opacity);
    target->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush.Get(), stroke);
}
void dot(float x, float y, unsigned rgb, float radius = 3.5f, float opacity = 1.f)
{
    pigment(rgb, opacity);
    target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius), brush.Get());
}

void wash_rgba(Rect region, unsigned top, float top_alpha, unsigned bottom, float bottom_alpha, float radius)
{
    const D2D1_GRADIENT_STOP stops[]{ {0.f, color(top, top_alpha)}, {1.f, color(bottom, bottom_alpha)} };
    ComPtr<ID2D1GradientStopCollection> palette;
    ComPtr<ID2D1LinearGradientBrush> gradient;
    if (FAILED(target->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &palette)) ||
        FAILED(target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(region.left, region.top), D2D1::Point2F(region.right, region.bottom)),
            palette.Get(), &gradient))) {
        fill(region, top, radius, top_alpha);
        return;
    }
    if (radius)
        target->FillRoundedRectangle(D2D1::RoundedRect(region, radius, radius), gradient.Get());
    else
        target->FillRectangle(region, gradient.Get());
}

void wash(Rect region, unsigned top, unsigned bottom, float radius)
{
    wash_rgba(region, top, 1.f, bottom, 1.f, radius);
}

LiquidGlassConfig make_card_glass_cfg(Rect card)
{
    LiquidGlassConfig cfg{};
    const float w = (std::max)(1.f, card.right - card.left);
    const float h = (std::max)(1.f, card.bottom - card.top);
    const bool has_mouse = (mouse.x >= 0.f && mouse.y >= 0.f);
    cfg.draw_glare = has_mouse && contains(card, mouse);
    if (cfg.draw_glare) {
        cfg.glare_x = std::clamp((mouse.x - card.left) / w, 0.f, 1.f);
        cfg.glare_y = std::clamp((mouse.y - card.top) / h, 0.f, 1.f);
    }
    cfg.border_alpha = 0.18f;
    cfg.specular_alpha = 0.48f;
    cfg.bottom_glow_alpha = 0.06f;
    return cfg;
}

void surface_card(Rect card, float radius = card_radius)
{
    const auto &theme = current_theme();
    if (is_liquid_glass_theme()) {
        wash_rgba(card, 0x0e111bu, 0.52f, 0x0b0e17u, 0.62f, radius);
        draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), card, radius, make_card_glass_cfg(card));
        return;
    }
    wash(card, theme.surface_top, theme.surface_bottom, radius);
    outline(card, theme.border, radius, .72f);
}

enum class Align { left, center, right };

void label(const std::wstring &value, Rect box, int size, unsigned rgb = current_theme().ink,
           DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL, Align align = Align::left,
           float opacity = 1.f, float min_size = 0.f)
{
    if (value.empty() || box.right <= box.left || box.bottom <= box.top)
        return;
    const auto key = static_cast<unsigned>(size * 1000 + weight);
    auto &format = formats[key];
    if (!format) {
        if (FAILED(fonts->CreateTextFormat(L"Segoe UI Variable Text", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                      DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(size), L"", &format)))
            return;
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (!ellipsis)
            fonts->CreateEllipsisTrimmingSign(format.Get(), &ellipsis);
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        format->SetTrimming(&trim, ellipsis.Get());
    }
    format->SetTextAlignment(align == Align::right ? DWRITE_TEXT_ALIGNMENT_TRAILING :
                              align == Align::center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    pigment(rgb, opacity);
    const auto length = static_cast<UINT32>(value.size());
    if (min_size > 0.f) {
        ComPtr<IDWriteTextLayout> text;
        const float width = box.right - box.left;
        if (SUCCEEDED(fonts->CreateTextLayout(value.c_str(), length, format.Get(),
                                               4096.f, box.bottom - box.top, &text))) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(text->GetMetrics(&metrics)) && metrics.widthIncludingTrailingWhitespace > width) {
                const float adjusted = (std::max)(min_size, (width - 1.f) * size /
                                                           metrics.widthIncludingTrailingWhitespace);
                text->SetFontSize(adjusted, {0, length});
            }
            text->SetMaxWidth(width);
            target->DrawTextLayout(D2D1::Point2F(box.left, box.top), text.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            return;
        }
    }
    target->DrawText(value.c_str(), length, format.Get(), box, brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void metric(Rect card, const wchar_t *title, const std::wstring &value, const std::wstring &detail,
            unsigned accent, bool headline = false)
{
    const auto &theme = current_theme();
    if (headline) {
        if (is_liquid_glass_theme()) {
            wash_rgba(card, 0x111728u, 0.54f, 0x0c101du, 0.64f, card_radius);
            draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), card, card_radius, make_card_glass_cfg(card));
        } else {
            wash(card, theme.hero_top, theme.hero_bottom, card_radius);
        }
    } else {
        surface_card(card);
    }
    const float x = card.left + 20, right = card.right - 14, y = card.top;
    const auto primary = theme.ink;
    const auto secondary = theme.muted;
    dot(x + 3, y + 20, accent);
    label(title, RectF(x + 14, y + 9, right, y + 31), 13, secondary, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    label(value, RectF(x, y + 29, right, y + 73), 31, primary, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::left, 1.f, 16.f);
    label(detail, RectF(x, y + 72, right, y + 94), 12, secondary, DWRITE_FONT_WEIGHT_NORMAL, Align::left, 1.f, 9.f);
}

std::wstring peak_text(const NetworkPeak &peak, bool dated, bool compact)
{
    if (!peak.rate)
        return dash;
    SYSTEMTIME utc{}, local{};
    FileTimeToSystemTime(&peak.time, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
    wchar_t time[32]{}, date[32]{}, speed[36]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, time, ARRAYSIZE(time));
    if (dated)
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &local, L"MMM d", date, ARRAYSIZE(date), nullptr);
    settings_format_speed(speed, ARRAYSIZE(speed), static_cast<double>(peak.rate));
    if (compact)
        return speed;
    return std::wstring(speed) + L" \u00b7 " + (dated ? std::wstring(date) + L" " : L"") + time;
}

void transferred_card(Rect card, bool available, ULONGLONG received, ULONGLONG sent, bool estimated)
{
    const auto &theme = current_theme();
    if (is_liquid_glass_theme()) {
        wash_rgba(card, 0x111728u, 0.54f, 0x0c101du, 0.64f, card_radius);
        draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), card, card_radius, make_card_glass_cfg(card));
    } else {
        wash(card, theme.hero_top, theme.hero_bottom, card_radius);
    }
    const float x = card.left + 16, y = card.top;
    const float divider = x + (card.right - x) * .46f;
    label(L"Data transferred", RectF(x, y + 8, divider - 4, y + 30), 13, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    label(available ? (estimated ? L"~" : L"") + bytes_text(received + sent) : dash,
          RectF(x, y + 28, divider - 3, y + 67),
          26, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::left, 1.f, 15.f);
    if (available) {
        label(L"IN  " + bytes_text(received), RectF(x, y + 67, divider - 3, y + 81), 11, theme.muted);
        label(L"OUT  " + bytes_text(sent), RectF(x, y + 80, divider - 3, y + 94), 11, theme.muted);
    }
    line(divider, y + 13, divider, card.bottom - 13, theme.border, .76f);
    const auto peaks = network_peaks();
    for (int i = 0; i < 2; ++i) {
        const auto &pair = i ? peaks.all_time : peaks.today;
        const float top = y + 8 + i * 43;
        const float left = divider + 10, right = card.right - 9;
        label(i ? L"All-time peak" : L"Peak today", RectF(left, top, right, top + 16), 11, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const bool compact = right - left < 136.f;
        label(L"\u2193 " + peak_text(pair[0], i != 0, compact), RectF(left, top + 15, right, top + 28),
              10, theme.accent, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        label(L"\u2191 " + peak_text(pair[1], i != 0, compact), RectF(left, top + 28, right, top + 41), 10, theme.muted);
    }
}

void legend(float x, float y, const wchar_t *first, const wchar_t *second_name,
            unsigned first_color, unsigned second_color, float distance)
{
    dot(x, y + 9, first_color);
    label(first, RectF(x + 9, y, x + distance - 5, y + 18), 11, current_theme().muted);
    dot(x + distance, y + 9, second_color);
    label(second_name, RectF(x + distance + 9, y, x + distance + 77, y + 18), 11, current_theme().muted);
}

std::wstring axis_label(int index, bool full)
{
    const int days = range_days();
    if (days == 1) {
        wchar_t value[32]{};
        if (full)
            swprintf(value, ARRAYSIZE(value), L"%02d:00\u2013%02d:00", index, index + 1);
        else
            swprintf(value, ARRAYSIZE(value), L"%02d:00", index);
        return value;
    }
    const auto first = range_start();
    const auto units = days_per_bin(days);
    const auto from = usage_day_number(usage_calendar_date(first, index * units));
    auto label = date_text(from, days == 7 && !full ? L"ddd" : L"MMM d");
    if (units > 1 && full) {
        const auto through = usage_day_number(usage_calendar_date(first, (std::min)(days, (index + 1) * units) - 1));
        if (through != from)
            label += L" \u2013 " + date_text(through, L"MMM d");
    }
    return label;
}

Rect chart_bounds(Rect card)
{
    return RectF(card.left + 70, card.top + 65, card.right - 20, card.bottom - 43);
}

void chart(Rect card, bool screen)
{
    const auto &theme = current_theme();
    surface_card(card);
    const float x = card.left + 17, right = card.right - 16, y = card.top;
    label(screen ? L"Screen activity" : L"Network traffic", RectF(x, y + 12, right, y + 37),
          16, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    legend(x + 4, y + 40, screen ? L"Measured" : L"Download", screen ? L"Estimated" : L"Upload",
           screen ? theme.measured : theme.download, screen ? theme.estimated : theme.upload, 87);

    const auto &view = selected_view();
    const auto &net = view.network;
    const bool has_network = net.end_day == range_end() && net.available;
    const auto recorded = [&](int index) {
        return has_network && static_cast<size_t>(index) < net.recorded.size() && net.recorded[index];
    };
    const int count = static_cast<int>(screen_bins.size());
    if (!count)
        return;
    const auto plot = chart_bounds(card);
    const bool single_day = range_days() == 1;
    const float spacing = (plot.right - plot.left) / count;
    const int hover = contains(plot, mouse) ? static_cast<int>((mouse.x - plot.left) / spacing) : -1;
    auto values = [&](int index) -> DailyAppsSnapshot::Traffic {
        if (screen)
            return {screen_bins[index].measured, screen_bins[index].estimated};
        if (recorded(index))
            return net.timeline[index];
        return {};
    };

    ULONGLONG maximum = 0;
    for (int i = 0; i < count; ++i) {
        const auto value = values(i);
        maximum = (std::max)(maximum, value.received + value.sent);
    }
    if (screen) {
        const auto resolution = single_day ? 30 * 60 * second : 2 * hour;
        maximum = (std::max)(resolution, (maximum + resolution - 1) / resolution * resolution);
    } else if (maximum) {
        const double step = (std::max)(1.0, .5 * std::pow(10.0, std::floor(std::log10(static_cast<double>(maximum)))));
        maximum = static_cast<ULONGLONG>(std::ceil(maximum / step) * step);
    }
    if (hover >= 0) {
        const float left = plot.left + hover * spacing;
        fill(RectF(left, plot.top, left + spacing, plot.bottom), theme.control, 4, .74f);
    }

    for (int i = 0; i < 3; ++i) {
        const float level = plot.bottom - (plot.bottom - plot.top) * .5f * i;
        line(plot.left, level, plot.right, level, theme.border, .23f);
        if (maximum) {
            const auto amount = maximum * i / 2;
            std::wstring tick = !i ? L"0" : screen ?
                (!single_day ? std::to_wstring(amount / hour) + L" h" :
                 std::to_wstring(amount / (60 * second)) + L" m") : bytes_text(amount);
            label(tick, RectF(x, level - 8, plot.left - 8, level + 9), 10, theme.muted,
                DWRITE_FONT_WEIGHT_NORMAL, Align::right);
        }
    }
    const float bar_width = (std::min)(29.0f, spacing * (count > 14 ? .73f : .62f));
    const int max_labels = (std::max)(2, static_cast<int>((plot.right - plot.left) / 44));
    const int stride = (std::max)(1, (count + max_labels - 1) / max_labels);
    for (int i = 0; i < count; ++i) {
        const auto value = values(i);
        const float left = plot.left + (i + .5f) * spacing - bar_width * .5f;
        float bottom = plot.bottom;
        if (maximum) {
            const auto draw_bar = [&](ULONGLONG amount, unsigned bar_rgb) {
                if (amount) {
                    const float height = (std::max)(1.0f, static_cast<float>(
                        static_cast<double>(amount) / maximum * (plot.bottom - plot.top)));
                    fill(RectF(left, bottom - height, left + bar_width, bottom), bar_rgb,
                         (std::min)(2.5f, height * .35f));
                    bottom -= height;
                }
            };
            draw_bar(value.received, screen ? theme.measured : theme.download);
            draw_bar(value.sent, screen ? theme.estimated : theme.upload);
        }
        if (!single_day && (screen ? !screen_bins[i].available : !recorded(i)))
            fill(RectF(left, plot.bottom - 2, left + bar_width, plot.bottom), theme.border, 1, .34f);
        if (i % stride == 0) {
            const float center = left + bar_width * .5f;
            label(axis_label(i, false), RectF(center - 26, plot.bottom + 4, center + 26, plot.bottom + 21),
                  10, theme.muted, DWRITE_FONT_WEIGHT_NORMAL, Align::center);
        }
    }

    std::wstring detail;
    if (hover >= 0) {
        const auto value = values(hover);
        detail = axis_label(hover, true) + L"  \u00b7  ";
        if (screen)
            detail += value.received || value.sent || screen_bins[hover].available ?
                (value.sent ? L"~" : L"") + format_activity_time((value.received + value.sent) / second) :
                L"No screen time recorded";
        else
            detail += recorded(hover) ?
                L"\u2193 " + bytes_text(value.received) + L"   \u2191 " + bytes_text(value.sent) :
                L"No sample available";
    } else if (screen) {
        detail = !single_day ? std::to_wstring(days_with_screen) + L" of " + std::to_wstring(range_days()) +
            L" days with screen activity history" :
            has_estimates ? L"Estimates use Windows power history" : L"Screen time recorded by DexAura";
    } else {
        detail = view.loading && !has_network ? L"Reading Windows network history\u2026" :
            !has_network ? L"Windows network history is unavailable" :
            net.chart_partial ? L"Some traffic has no interval breakdown" :
            L"Windows usage totals can arrive with a delay";
    }
    label(detail, RectF(x, card.bottom - 27, right, card.bottom - 6), 11, theme.muted);
}

void request_visible_icons(const Layout &area)
{
    if (active_section != NavSection::Dashboard || !icon_loader || icon_loader->busy())
        return;
    std::vector<AppUsage> pending;
    std::unordered_map<std::wstring, bool> keys;
    const auto last = (std::min)(rows.size(), static_cast<size_t>(first_row + std::ceil(area.row_count) + 2));
    for (size_t i = first_row; i < last && pending.size() < 9; ++i) {
        const auto &row = *rows[i];
        if (icons.find(row.key) == icons.end() && keys.try_emplace(row.key, true).second)
            pending.push_back(row.app);
    }
    icon_loader->load(std::move(pending), static_cast<unsigned>((std::clamp)(px(24), 16, 96)));
}

int maximum_scroll(const Layout &area)
{
    return (std::max)(0, static_cast<int>(rows.size()) - static_cast<int>(area.row_count));
}

Rect scroll_track(const Layout &area)
{
    return RectF(area.list.right + 3, area.list.top + 3, area.list.right + 8, area.list.bottom - 4);
}

Rect quota_button(const Layout &area, float y)
{
    return RectF(area.stops[5] + 10, y + 7, area.stops[6], y + row_height - 7);
}

std::wstring quota_text(const AppUsage &app)
{
    const auto *limit = find_app_quota(quotas, app.identity.c_str());
    if (!limit)
        return L"Set limit";
    if (!quota_ready)
        return quota_setup ? L"Enabling\u2026" : L"Enable limit";
    const auto *state = find_quota_usage(quota_status, app.identity.c_str());
    if (state && state->error)
        return L"Filter error";
    if (state && state->blocked)
        return L"Blocked";
    if (limit->allowed_day == quota_day())
        return L"Allowed today";
    return bytes_text(limit->limit);
}

Rect search_button(const Layout &area)
{
    return RectF(area.apps.right - 42, area.apps.top + 9, area.apps.right - 14, area.apps.top + 32);
}

void place_search(const Layout &area)
{
    if (!search_edit)
        return;
    const auto button = search_button(area);
    SetWindowPos(search_edit, HWND_TOP, px(button.left - 150), px(button.top + 2), px(143), px(20),
                 SWP_NOACTIVATE);
}

void app_table(const Layout &area, bool list_only = false)
{
    const auto card = area.apps, heading = area.headings, list = area.list;
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();
    if (list_only) {
        if (glass)
            wash_rgba(card, 0x0e111bu, 0.52f, 0x0b0e17u, 0.62f, card_radius);
        else
            wash(card, theme.surface_top, theme.surface_bottom, card_radius);
    } else {
        surface_card(card);
        label(L"Usage by app", RectF(card.left + 17, card.top + 4, card.right - 15, card.top + 35), 16,
              theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const auto relevant = app_query.empty() ? apps.size() : static_cast<size_t>(
            std::count_if(rows.begin(), rows.end(), [](const auto *row) { return !row->indented; }));
        const auto count = std::to_wstring(relevant) + (relevant == 1 ? L" app" : L" apps");
        label(count, RectF(card.left + 160, card.top + 4, card.right - (search_edit ? 201 : 53), card.top + 35), 12, theme.muted,
              DWRITE_FONT_WEIGHT_NORMAL, Align::right);
        const auto search = search_button(area);
        const float cx = (search.left + search.right) / 2 - 1, cy = (search.top + search.bottom) / 2 - 1;
        if (contains(search, mouse) || search_edit)
            fill(search, theme.control, 6, glass ? 0.65f : 1.f);
        pigment(theme.accent);
        target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 4, 4), brush.Get(), 1.6f);
        line(cx + 3, cy + 3, cx + 7, cy + 7, theme.accent);
        fill(heading, theme.control, 8, glass ? 0.55f : 1.f);
        for (int i = 0; i < 5; ++i) {
            auto value = std::wstring(columns[i]);
            if (sort_column == i)
                value += ascending ? L"  \u2191" : L"  \u2193";
            label(value, RectF(area.stops[i] + (i ? 1 : 0), heading.top, area.stops[i + 1] - 1, heading.bottom), 11,
                  sort_column == i ? theme.accent : theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD, i ? Align::right : Align::left);
        }
        label(L"Daily limit", RectF(area.stops[5] + 10, heading.top, area.stops[6], heading.bottom), 11,
              theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
    }

    target->PushAxisAlignedClip(list, D2D1_ANTIALIAS_MODE_ALIASED);
    if (rows.empty()) {
        label(app_query.empty() ? L"No recorded app usage for this period" : L"No matching apps",
              RectF(list.left + 11, list.top + 5, list.right - 9, list.top + 39), 13, theme.muted);
    }
    const bool dark = is_dark_theme();
    for (size_t i = first_row; i < rows.size(); ++i) {
        const auto &row = *rows[i];
        const float y = list.top + (i - first_row) * row_height;
        if (y >= list.bottom)
            break;
        const auto bounds = RectF(list.left, y + 2, list.right, y + row_height);
        if (contains(bounds, mouse))
            fill(bounds, theme.control, 4, .63f);
        line(list.left + 10, y + row_height, list.right - 9, y + row_height, theme.border, glass ? .36f : .64f);
        const bool group = !row.children.empty();
        const bool child = row.indented;
        const float start = area.stops[0], left = start + (child ? 36 : 20);
        if (group) {
            const float x = start + 3, middle = y + row_height / 2;
            if (!app_query.empty() || expanded.count(row.key)) {
                line(x, middle - 2, x + 4, middle + 2, theme.accent);
                line(x + 4, middle + 2, x + 8, middle - 2, theme.accent);
            } else {
                line(x + 2, middle - 4, x + 6, middle, theme.accent);
                line(x + 6, middle, x + 2, middle + 4, theme.accent);
            }
        } else if (child) {
            line(start + 11, y + 4, start + 11, y + 20, theme.accent, .4f);
            line(start + 11, y + 20, start + 23, y + 20, theme.accent, .4f);
        }
        const auto icon_box = RectF(left, y + 8, left + 24, y + 32);
        auto found = icons.find(row.key);
        if (found != icons.end()) {
            auto &icon = found->second;
            if (!icon.image && !icon.pixels.pixels.empty()) {
                const auto edge = icon.pixels.edge;
                auto properties = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                target->CreateBitmap(D2D1::SizeU(edge, edge), icon.pixels.pixels.data(), edge * 4, properties, &icon.image);
            }
            if (icon.image) {
                if (icon.pixels.dark)
                    fill(RectF(left - 2, y + 6, left + 26, y + 34), 0xffffffu, 6, dark ? 0.86f : 1.0f);
                target->DrawBitmap(icon.image.Get(), icon_box);
            }
        }
        if (found == icons.end() || !found->second.image) {
            fill(icon_box, theme.control, 6, glass ? 0.65f : 1.f);
            label(app_initial(row.app), icon_box, 12, theme.accent, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
        }
        label(row.app.name, RectF(left + 34, y, area.stops[1] - 7, y + row_height), 13,
              child ? theme.muted : theme.ink, child ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const bool has_total = row.app.received || row.app.sent;
        for (int col = 1; col <= 4; ++col)
            label(row.stats[col - 1], RectF(area.stops[col], y, area.stops[col + 1] - 1, y + row_height), 12,
                  col == 3 && has_total ? theme.accent : theme.muted,
                  col == 3 ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, Align::right);
        if (!row.limit.empty()) {
            const auto button = quota_button(area, y);
            fill(button, contains(button, mouse) ? theme.control_hover : theme.control, 7, glass ? 0.72f : 1.f);
            const bool err_or_blocked = (row.limit == L"Blocked" || row.limit == L"Filter error");
            const unsigned btn_ink = err_or_blocked ? (dark ? 0xff7b82u : 0x9d3236u) : theme.accent;
            label(row.limit, button, 11, btn_ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
        }
    }
    target->PopAxisAlignedClip();

    const int last = maximum_scroll(area);
    if (last) {
        const auto track = scroll_track(area);
        const auto height = track.bottom - track.top;
        const float thumb = (std::max)(14.0f, height * area.row_count / rows.size());
        const float y = track.top + (height - thumb) * first_row / last;
        fill(track, theme.control, 2.5f, glass ? 0.55f : 1.f);
        fill(RectF(track.left, y, track.right, y + thumb), theme.accent, 2.5f, .52f);
    }
}

Rect caption_button(float width, int button)
{
    if (button == theme_button)
        return RectF(width - 232, 5, width - 144, 31);
    const float left = width - 132 + (button - 1) * 41;
    return RectF(left, 5, left + 37, 31);
}

int caption_at(float width, D2D1_POINT_2F point)
{
    for (int i = 1; i <= theme_button; ++i)
        if (contains(caption_button(width, i), point))
            return i;
    return 0;
}

constexpr unsigned theme_rows = THEME_FIRST_DARK_VARIANT - THEME_FIRST_VARIANT + 1;
constexpr unsigned follow_windows_choice = theme_count;
constexpr unsigned backdrop_choice = theme_count + 1;

unsigned theme_choices()
{
    return theme_count + (is_liquid_glass_theme() ? 2 : 1);
}

Rect theme_menu_bounds(float width)
{
    const float right = width - 144.f;
    return RectF(right - 324.f, 38.f, right,
                 38.f + 80.f + 28.f * theme_rows + (is_liquid_glass_theme() ? 28.f : 0.f));
}

Rect theme_option(float width, unsigned index)
{
    const auto menu = theme_menu_bounds(width);
    if (index == theme_count)
        return RectF(menu.left + 8.f, menu.top + 7.f, menu.right - 8.f, menu.top + 37.f);
    const float col_w = (menu.right - menu.left - 16.f - 6.f) * 0.5f;
    if (index == THEME_LIQUID_GLASS || index == backdrop_choice) {
        const float top = menu.top + 46.f + 28.f * (theme_rows + (index == backdrop_choice));
        return RectF(menu.left + 8.f, top, menu.right - 8.f, top + 26.f);
    }
    const bool dark = index == THEME_DARK || index >= THEME_FIRST_DARK_VARIANT;
    const unsigned row = index < THEME_FIRST_VARIANT ? 0 :
        index - (dark ? THEME_FIRST_DARK_VARIANT : THEME_FIRST_VARIANT) + 1;
    const float left = menu.left + 8.f + (dark ? col_w + 6.f : 0);
    const float top = menu.top + 46.f + 28.f * row;
    return RectF(left, top, left + col_w, top + 26.f);
}

int theme_at(float width, D2D1_POINT_2F point)
{
    if (palette_menu)
        for (unsigned i = 0; i < theme_choices(); ++i)
            if (contains(theme_option(width, i), point))
                return static_cast<int>(i);
    return -1;
}

void draw_liquid_glass_swatch(Rect pill)
{
    const float mid_y = (pill.top + pill.bottom) * 0.5f;
    wash_rgba(pill, 0x2a4672u, 0.92f, 0x101728u, 0.96f, 5.f);
    fill(RectF(pill.left + 11.f, mid_y - 3.f, pill.right - 2.f, mid_y + 5.f), 0x72c2ffu, 3.5f, 0.72f);
    line(pill.left + 3.f, pill.top + 1.2f, pill.right - 3.f, pill.top + 1.2f, 0xffffffu, 0.92f);
    outline(pill, 0xffffffu, 5.f, 0.48f, 1.f);
}

bool apply_theme_menu_glass_backdrop(float width)
{
    const auto bounds = theme_menu_bounds(width);
    if (!is_liquid_glass_theme())
        return false;
    GdiFlush();
    const RECT menu_px{px(bounds.left), px(bounds.top), px(bounds.right), px(bounds.bottom)};
    LiquidGlassConfig menu_cfg{};
    menu_cfg.scale = -108.f;
    menu_cfg.chroma = 6.f;
    menu_cfg.border = 0.07f;
    menu_cfg.map_blur = 11.f;
    menu_cfg.blur = 7.5f;
    menu_cfg.saturate = 1.5f;
    menu_cfg.radius = 15.f;
    menu_cfg.tint_top = 0x0e0e16u;
    menu_cfg.tint_top_alpha = 0.52f;
    menu_cfg.tint_bottom = 0x0e0e16u;
    menu_cfg.tint_bottom_alpha = 0.66f;
    menu_cfg.draw_glare = true;
    if (contains(bounds, mouse)) {
        menu_cfg.glare_x = std::clamp((mouse.x - bounds.left) / (std::max)(1.f, bounds.right - bounds.left), 0.f, 1.f);
        menu_cfg.glare_y = std::clamp((mouse.y - bounds.top) / (std::max)(1.f, bounds.bottom - bounds.top), 0.f, 1.f);
    } else {
        menu_cfg.glare_x = 0.25f;
        menu_cfg.glare_y = 0.15f;
    }
    menu_cfg.border_alpha = 0.28f;
    menu_cfg.specular_alpha = 0.62f;
    menu_cfg.bottom_glow_alpha = 0.08f;
    return apply_liquid_glass_dc_region(surface_dc, surface_size.cx, surface_size.cy, menu_px, dpi, menu_cfg);
}

void draw_theme_menu(float width, bool glass_backdrop_applied)
{
    const auto &theme = current_theme();
    const auto bounds = theme_menu_bounds(width);
    const bool glass = is_liquid_glass_theme();

    if (!glass_backdrop_applied) {
        fill(RectF(bounds.left, bounds.top + 3, bounds.right, bounds.bottom + 4), theme.ink, 14, .13f);
        surface_card(bounds);
    }

    line(bounds.left + 12.f, bounds.top + 42.f, bounds.right - 12.f, bounds.top + 42.f,
         glass ? 0xffffffu : theme.border, glass ? 0.16f : 0.45f);

    const int hovered_theme = theme_at(width, mouse);
    for (unsigned i = 0; i < theme_choices(); ++i) {
        const auto row = theme_option(width, i);
        const bool is_hl = hovered_theme >= 0 ? hovered_theme == static_cast<int>(i) : theme_focus == i;
        if (is_hl) {
            if (glass) {
                fill(row, 0xffffffu, 7.f, 0.14f);
                outline(row, 0xffffffu, 7.f, 0.22f, 1.f);
            } else {
                fill(row, theme.control, 6.f);
            }
        }
        const float left = row.left + 10.f;
        const float mid_y = (row.top + row.bottom) * 0.5f;
        if (i == backdrop_choice) {
            label(desktop_glass_paused ? L"Resume live backdrop" : L"Pause live backdrop for screen sharing",
                  RectF(left, row.top, row.right - 8.f, row.bottom), 12, theme.ink);
        } else if (i == follow_windows_choice) {
            label(L"Follow Windows appearance", RectF(left, row.top, row.right - 24.f, row.bottom),
                  13, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        } else {
            const auto &choice = themes[i];
            const Rect pill = RectF(left, mid_y - 7.f, left + 23.f, mid_y + 7.f);
            if (is_liquid_glass_theme(choice)) {
                draw_liquid_glass_swatch(pill);
            } else {
                wash(pill, choice.hero_top, choice.hero_bottom, 5.f);
                fill(RectF(left + 13.f, mid_y - 3.f, left + 23.f, mid_y + 5.f), choice.water_bottom, 3.f);
            }
            label(choice.name, RectF(left + 31.f, row.top, row.right - 20.f, row.bottom),
                  12, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
        if (i == (settings_theme_automatic() ? theme_count : settings_theme()))
            label(L"\u2713", RectF(row.right - 21.f, row.top, row.right - 3.f, row.bottom),
                  12, theme.accent, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
    }
}

RECT sidebar_today_damage(const Layout &area)
{
    return {px(10.f), px(area.height - 136.f), px(sidebar_width - 10.f), px(area.height - 12.f)};
}

void draw_sidebar(float height)
{
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();
    if (glass)
        fill(RectF(0.f, 0.f, sidebar_width, height), 0x080a12u, 0.f, 0.22f);
    line(sidebar_width, 0.f, sidebar_width, height, glass ? 0xffffffu : theme.border, glass ? 0.14f : 0.45f);

    if (contains(logo_bounds(), mouse)) fill(logo_bounds(), theme.control_hover, 8.f, .65f);
    if (brand_wordmark) {
        constexpr float width = 124.f;
        constexpr float height = width * DEXAURA_WORDMARK_HEIGHT / DEXAURA_WORDMARK_WIDTH;
        const auto box = RectF(19.f, 27.5f - height / 2, 19.f + width, 27.5f + height / 2);
        const auto antialias = target->GetAntialiasMode();
        target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        pigment(theme.ink);
        target->FillOpacityMask(brand_wordmark.Get(), brush.Get(), D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &box);
        target->SetAntialiasMode(antialias);
    } else {
        label(L"DexAura", RectF(19.f, 13.f, sidebar_width - 10.f, 42.f), 16, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }

    const auto draw_nav_item = [&](Rect box, const wchar_t *text, NavSection section) {
        const bool active = active_section == section;
        if (active) {
            if (glass) {
                wash_rgba(box, 0x1a2338u, 0.64f, 0x121928u, 0.74f, 9.f);
                draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), box, 9.f, make_card_glass_cfg(box));
                outline(box, theme.accent, 9.f, 0.60f, 1.1f);
            } else {
                wash(box, theme.control_hover, theme.control, 8.f);
                outline(box, theme.accent, 8.f, 0.8f, 1.2f);
            }
            const float middle = (box.top + box.bottom) * .5f;
            fill(RectF(box.left + 1.f, middle - 10.f, box.left + 4.f, middle + 10.f), theme.accent, 1.5f);
        } else {
            if (contains(box, mouse)) {
                if (glass)
                    fill(box, 0xffffffu, 9.f, 0.10f);
                else
                    fill(box, theme.control, 8.f, 0.5f);
            }
        }
        const float x = box.left + 22.f, y = (box.top + box.bottom) * .5f;
        const unsigned icon = active ? theme.accent : theme.muted;
        switch (section) {
        case NavSection::Dashboard:
            outline(RectF(x - 8,y - 7,x + 8,y + 7), icon, 2, 1, 1.3f);
            line(x - 5,y + 3,x - 2,y,icon,1,1.4f);
            line(x - 2,y,x + 1,y + 2,icon,1,1.4f);
            line(x + 1,y + 2,x + 5,y - 3,icon,1,1.4f);
            break;
        case NavSection::Taskbar:
            outline(RectF(x - 9,y - 6,x + 9,y + 6), icon, 2, 1, 1.3f);
            line(x - 8,y + 1,x + 8,y + 1,icon,1,1.2f);
            dot(x - 4,y + 3.5f,icon,0.9f);
            dot(x,y + 3.5f,icon,0.9f);
            dot(x + 4,y + 3.5f,icon,0.9f);
            break;
        case NavSection::Terminal:
            outline(RectF(x - 9,y - 7,x + 9,y + 7), icon, 2, 1, 1.3f);
            line(x - 5,y - 3,x - 1,y,icon,1,1.35f);
            line(x - 1,y,x - 5,y + 3,icon,1,1.35f);
            line(x + 1,y + 3,x + 5,y + 3,icon,1,1.35f);
            break;
        case NavSection::Pointer:
            line(x - 5,y - 8,x - 5,y + 6,icon,1,1.45f);
            line(x - 5,y - 8,x + 7,y + 1,icon,1,1.45f);
            line(x + 7,y + 1,x + 1,y + 2,icon,1,1.45f);
            line(x + 1,y + 2,x + 4,y + 7,icon,1,1.45f);
            line(x - 5,y + 6,x - 1,y + 2,icon,1,1.45f);
            break;
        case NavSection::Fonts:
            line(x - 9,y + 6,x - 4,y - 6,icon,1,1.45f);
            line(x - 4,y - 6,x + 1,y + 6,icon,1,1.45f);
            line(x - 7,y + 2,x - 1,y + 2,icon,1,1.45f);
            outline(RectF(x + 3,y - 1,x + 8,y + 5), icon, 2, 1, 1.35f);
            line(x + 8,y - 1,x + 8,y + 6,icon,1,1.35f);
            break;
        case NavSection::Settings:
            for (int i = 0; i < 3; ++i) {
                const float yy = y - 5.f + i * 5.f;
                const float offset = i % 2 ? 2.5f : -2.5f;
                line(x - 7,yy,x + 7,yy,icon,1,1.3f);
                dot(x + offset,yy,icon,2.f);
            }
            break;
        }
        label(text, RectF(box.left + 42.f, box.top, box.right, box.bottom), 13,
              active ? theme.accent : theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    };

    for (int i = 0; i < static_cast<int>(ARRAYSIZE(nav_labels)); ++i)
        draw_nav_item(nav_bounds(i), nav_labels[i], static_cast<NavSection>(i));
    if (nav_tip && nav_hover >= 0) {
        const float top = nav_bounds(ARRAYSIZE(nav_labels) - 1).bottom + 10.f;
        const auto tooltip = RectF(13.f, top, sidebar_width - 13.f, top + 29.f);
        fill(tooltip, theme.surface_top, 6.f);
        outline(tooltip, theme.border, 6.f, .9f);
        label(nav_tips[nav_hover], tooltip, 11, theme.ink, DWRITE_FONT_WEIGHT_NORMAL, Align::center);
    }

    if (active_section == NavSection::Dashboard && height >= 465.f) {
        const Rect section = RectF(14.f, height - 132.f, sidebar_width - 14.f, height - 16.f);
        surface_card(section, 10.f);
        const float top = section.top;
        const float left = section.left + 12.f, right = section.right - 12.f;
        const auto usage = latest_meter_usage();
        label(L"Today", RectF(left, top + 6, right, top + 28), 13, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        label(L"Network", RectF(left, top + 32, right, top + 47), 11, theme.muted);
        label(usage.available ? (usage.estimated ? L"~" : L"") + bytes_text(usage.received + usage.sent) : dash,
              RectF(left, top + 46, right, top + 70), 17, theme.ink);
        label(L"Screen on", RectF(left, top + 72, right, top + 87), 11, theme.muted);
        bool estimated = false;
        const auto seconds = activity_screen_seconds(&estimated);
        label((estimated ? L"~" : L"") + format_activity_time(seconds),
              RectF(left, top + 86, right, top + 110), 17, theme.ink);
    }

}

void ensure_preview_wallpaper(Rect preview_card)
{
    const HMONITOR mon = MonitorFromWindow(report, MONITOR_DEFAULTTONEAREST);
    if (!preview_wallpaper.ready() || preview_wp_mon != mon) {
        preview_wallpaper.ensure_wallpaper_monitor(mon);
        preview_wp_bmp.Reset();
        preview_tb_bmp.Reset();
        preview_wp_mon = mon;
    }
    const LiquidGlassBackdrop *src_bg = preview_wallpaper.ready() ? &preview_wallpaper :
        (report_backdrop.ready() ? &report_backdrop : nullptr);
    if (!src_bg)
        return;

    const int dst_w = (std::max)(1, px(preview_card.right - preview_card.left));
    const int dst_h = (std::max)(1, px(preview_card.bottom - preview_card.top));
    if (preview_wp_bmp && preview_wp_w == dst_w && preview_wp_h == dst_h && preview_wp_dpi == dpi)
        return;

    const int src_w = src_bg->width();
    const int src_h = src_bg->height();
    std::vector<DWORD> raw;
    if (!src_bg->sample_region(src_bg->origin_left(), src_bg->origin_top(), src_w, src_h, raw) ||
        raw.size() < static_cast<size_t>(src_w) * src_h)
        return;

    preview_wp_pixels.resize(static_cast<size_t>(dst_w) * dst_h);
    const double sx = static_cast<double>(src_w) / dst_w;
    const double sy = static_cast<double>(src_h) / dst_h;
    const double step = (std::min)(sx, sy);
    const double crop_w = step * dst_w;
    const double crop_h = step * dst_h;
    const double x0 = (src_w - crop_w) * 0.5;
    const double y0 = (src_h - crop_h) * 0.88; // frame lower horizon & desktop taskbar band

    for (int y = 0; y < dst_h; ++y) {
        const double fy = std::clamp(y0 + y * step, 0.0, static_cast<double>(src_h - 1));
        const int iy0 = static_cast<int>(fy);
        const int iy1 = (std::min)(iy0 + 1, src_h - 1);
        const float ty = static_cast<float>(fy - iy0);
        for (int x = 0; x < dst_w; ++x) {
            const double fx = std::clamp(x0 + x * step, 0.0, static_cast<double>(src_w - 1));
            const int ix0 = static_cast<int>(fx);
            const int ix1 = (std::min)(ix0 + 1, src_w - 1);
            const float tx = static_cast<float>(fx - ix0);

            const DWORD p00 = raw[static_cast<size_t>(iy0) * src_w + ix0];
            const DWORD p10 = raw[static_cast<size_t>(iy0) * src_w + ix1];
            const DWORD p01 = raw[static_cast<size_t>(iy1) * src_w + ix0];
            const DWORD p11 = raw[static_cast<size_t>(iy1) * src_w + ix1];

            auto interp = [&](int shift) -> DWORD {
                const float c00 = static_cast<float>((p00 >> shift) & 0xffu);
                const float c10 = static_cast<float>((p10 >> shift) & 0xffu);
                const float c01 = static_cast<float>((p01 >> shift) & 0xffu);
                const float c11 = static_cast<float>((p11 >> shift) & 0xffu);
                const float top = c00 + (c10 - c00) * tx;
                const float bot = c01 + (c11 - c01) * tx;
                const unsigned v = static_cast<unsigned>(std::lround(top + (bot - top) * ty));
                return std::clamp(v, 0u, 255u) << shift;
            };
            preview_wp_pixels[static_cast<size_t>(y) * dst_w + x] =
                0xff000000u | interp(16) | interp(8) | interp(0);
        }
    }

    preview_wp_bmp.Reset();
    preview_tb_bmp.Reset();
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi), static_cast<float>(dpi));
    if (SUCCEEDED(target->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(dst_w), static_cast<UINT32>(dst_h)),
                                       preview_wp_pixels.data(), static_cast<UINT32>(dst_w * 4), props, &preview_wp_bmp))) {
        preview_wp_w = dst_w;
        preview_wp_h = dst_h;
        preview_wp_dpi = dpi;
    }
}

void ensure_preview_taskbar_glass(Rect preview_card, Rect tb)
{
    const int mode = studio_taskbar.mode;
    if (mode != TB_MODE_LIQUID_GLASS && mode != TB_MODE_ACRYLIC && mode != TB_MODE_BLUR)
        return;
    if (preview_wp_pixels.empty() || preview_wp_w <= 0 || preview_wp_h <= 0)
        return;

    const int tb_w = (std::max)(1, px(tb.right - tb.left));
    const int tb_h = (std::max)(1, px(tb.bottom - tb.top));
    const int rel_x = std::clamp(px(tb.left - preview_card.left), 0, (std::max)(0, preview_wp_w - tb_w));
    const int rel_y = std::clamp(px(tb.top - preview_card.top), 0, (std::max)(0, preview_wp_h - tb_h));

    if (preview_tb_bmp && preview_tb_w == tb_w && preview_tb_h == tb_h &&
        preview_tb_mode == mode && preview_tb_rgb == studio_taskbar.color_rgb &&
        preview_tb_alpha == studio_taskbar.alpha && preview_tb_dpi == dpi &&
        preview_tb_mon == preview_wp_mon)
        return;

    std::vector<DWORD> dst(static_cast<size_t>(tb_w) * tb_h, 0);
    std::vector<DWORD> crop(static_cast<size_t>(tb_w) * tb_h, 0);
    for (int y = 0; y < tb_h; ++y) {
        const DWORD *src_row = preview_wp_pixels.data() + static_cast<size_t>(rel_y + y) * preview_wp_w + rel_x;
        std::memcpy(crop.data() + static_cast<size_t>(y) * tb_w, src_row, static_cast<size_t>(tb_w) * sizeof(DWORD));
    }

    LiquidGlassConfig cfg{};
    const float a = static_cast<float>(studio_taskbar.alpha) / 255.f;
    cfg.radius = 8.f;
    cfg.tint_top = studio_taskbar.color_rgb;
    cfg.tint_bottom = studio_taskbar.color_rgb;
    cfg.draw_glare = false;
    if (mode == TB_MODE_LIQUID_GLASS) {
        cfg.scale = -58.f;
        cfg.chroma = 4.5f;
        cfg.border = 0.08f;
        cfg.map_blur = 6.f;
        cfg.blur = 3.5f;
        cfg.saturate = 1.45f;
        cfg.tint_top_alpha = std::clamp(a * 0.85f, 0.14f, 0.72f);
        cfg.tint_bottom_alpha = std::clamp(a, 0.22f, 0.80f);
        cfg.border_alpha = 0.26f;
        cfg.specular_alpha = 0.70f;
        cfg.bottom_glow_alpha = 0.10f;
    } else if (mode == TB_MODE_ACRYLIC) {
        cfg.scale = 0.f;
        cfg.chroma = 0.f;
        cfg.border = 0.0f;
        cfg.map_blur = 0.f;
        cfg.blur = 7.5f;
        cfg.saturate = 1.25f;
        cfg.tint_top_alpha = a;
        cfg.tint_bottom_alpha = a;
        cfg.border_alpha = 0.18f;
        cfg.specular_alpha = 0.14f;
        cfg.bottom_glow_alpha = 0.02f;
    } else { // TB_MODE_BLUR
        cfg.scale = 0.f;
        cfg.chroma = 0.f;
        cfg.border = 0.f;
        cfg.map_blur = 0.f;
        cfg.blur = 5.5f;
        cfg.saturate = 1.12f;
        cfg.tint_top_alpha = a;
        cfg.tint_bottom_alpha = a;
        cfg.border_alpha = 0.14f;
        cfg.specular_alpha = 0.08f;
        cfg.bottom_glow_alpha = 0.0f;
    }

    const RECT region{0, 0, tb_w, tb_h};
    apply_liquid_glass_pixels(crop.data(), tb_w, tb_h, dst.data(), tb_w, tb_h, region, dpi, cfg, true);

    preview_tb_bmp.Reset();
    const auto props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi), static_cast<float>(dpi));
    if (SUCCEEDED(target->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(tb_w), static_cast<UINT32>(tb_h)),
                                       dst.data(), static_cast<UINT32>(tb_w * 4), props, &preview_tb_bmp))) {
        preview_tb_w = tb_w;
        preview_tb_h = tb_h;
        preview_tb_mode = mode;
        preview_tb_rgb = studio_taskbar.color_rgb;
        preview_tb_alpha = studio_taskbar.alpha;
        preview_tb_dpi = dpi;
        preview_tb_mon = preview_wp_mon;
    }
}

void draw_studio_toggle_pill(Rect box, const wchar_t *text, bool active, bool hovered)
{
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();
    if (active) {
        if (glass) {
            wash_rgba(box, 0x1c2740u, 0.78f, 0x131b2eu, 0.85f, 8.f);
            outline(box, theme.accent, 8.f, 0.85f, 1.2f);
            line(box.left + 6.f, box.top + 1.f, box.right - 6.f, box.top + 1.f, 0xffffffu, 0.36f);
        } else {
            wash(box, theme.control_hover, theme.control, 8.f);
            outline(box, theme.accent, 8.f, 0.90f, 1.2f);
        }
    } else {
        fill(box, hovered ? theme.control_hover : theme.control, 8.f, glass ? (hovered ? 0.62f : 0.42f) : (hovered ? 0.85f : 0.55f));
        outline(box, theme.border, 8.f, glass ? 0.25f : 0.42f);
    }
    label(text, RectF(box.left + 6.f, box.top, box.right - 6.f, box.bottom), 11,
          active ? theme.accent : theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
}

void capture_taskbar()
{
    const auto now = GetTickCount64();
    if (captured_at && now - captured_at < 5000)
        return;
    captured_at = now;
    captured_bar.Reset();
    const HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    RECT area{};
    MONITORINFO monitor{sizeof(monitor), {}, {}, 0};
    if (!bar || !IsWindowVisible(bar) || !GetWindowRect(bar, &area) ||
        !GetMonitorInfoW(MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !IntersectRect(&area, &area, &monitor.rcMonitor))
        return;
    const int width = area.right - area.left, height = area.bottom - area.top;
    if ((std::min)(width, height) < 12)
        return;
    for (int i = 1; i <= 5; ++i) {
        const POINT point{area.left + width * i / 6, area.top + height / 2};
        const auto window = GetAncestor(WindowFromPoint(point), GA_ROOT);
        wchar_t cls[48]{};
        GetClassNameW(window, cls, ARRAYSIZE(cls));
        if (window != bar && wcscmp(cls, L"NetMeter.TaskbarOverlay"))
            return;
    }
    const HDC desktop = GetDC(nullptr);
    if (!desktop)
        return;
    const HDC memory = CreateCompatibleDC(desktop);
    const int dst_width = (std::min)(width, 2048), dst_height = (std::min)(height, 2048);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), dst_width, -dst_height, 1, 32,
                      BI_RGB, 0, 0, 0, 0, 0};
    void *pixels = nullptr;
    const auto bitmap = memory ? CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    if (bitmap) {
        const auto previous = SelectObject(memory, bitmap);
        SetStretchBltMode(memory, HALFTONE);
        if (StretchBlt(memory, 0, 0, dst_width, dst_height, desktop, area.left, area.top,
                       width, height, SRCCOPY)) {
            const auto properties = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            target->CreateBitmap(D2D1::SizeU(dst_width, dst_height), pixels, dst_width * 4,
                                 properties, &captured_bar);
        }
        SelectObject(memory, previous);
        DeleteObject(bitmap);
    }
    if (memory)
        DeleteDC(memory);
    ReleaseDC(nullptr, desktop);
}

void draw_taskbar_preview(const StudioLayout &sl)
{
    const auto &theme = current_theme();
    const Rect card = sl.preview_card;
    const Rect tb = sl.tb_rect;

    ensure_preview_wallpaper(card);
    if (preview_wp_bmp) {
        ComPtr<ID2D1BitmapBrush> wp_brush;
        if (SUCCEEDED(target->CreateBitmapBrush(
                preview_wp_bmp.Get(),
                D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR),
                D2D1::BrushProperties(1.f, D2D1::Matrix3x2F::Translation(card.left, card.top)),
                &wp_brush))) {
            target->FillRoundedRectangle(D2D1::RoundedRect(card, 14.f, 14.f), wp_brush.Get());
        } else {
            fill(card, 0x182030u, 14.f);
        }
    } else {
        const D2D1_GRADIENT_STOP stops[]{ {0.f, color(0x182238u)}, {0.5f, color(0x281e3cu)}, {1.f, color(0x0d263cu)} };
        ComPtr<ID2D1GradientStopCollection> palette;
        ComPtr<ID2D1LinearGradientBrush> wp_grad;
        if (SUCCEEDED(target->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &palette)) &&
            SUCCEEDED(target->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(card.left, card.top),
                                                    D2D1::Point2F(card.right, card.bottom)),
                palette.Get(), &wp_grad))) {
            target->FillRoundedRectangle(D2D1::RoundedRect(card, 14.f, 14.f), wp_grad.Get());
        } else {
            fill(card, 0x182030u, 14.f);
        }
    }

    wash_rgba(RectF(card.left, card.top, card.right, card.top + 89.f),
              0x080b12u, 0.85f, 0x080b12u, 0.45f, 14.f);
    outline(card, theme.border, 14.f, 0.65f);

    const float left = card.left + 14.f, right = card.right - 14.f;
    label(L"Current taskbar", RectF(left, card.top + 5, right, card.top + 25),
          12, 0xf5f7fbu, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    fill(sl.capture_btn, 0x101723u, 5.f, contains(sl.capture_btn, mouse) ? .95f : .74f);
    label(L"Refresh capture", sl.capture_btn, 11, 0xf5f7fbu, DWRITE_FONT_WEIGHT_NORMAL, Align::center);
    capture_taskbar();
    const auto strip = RectF(left, card.top + 28.f, right, card.top + 67.f);
    fill(strip, 0x111824, 4.f, .9f);
    if (captured_bar) {
        const auto dimensions = captured_bar->GetSize();
        const auto fit = (std::min)((strip.right - strip.left) / dimensions.width,
                                    (strip.bottom - strip.top) / dimensions.height);
        const float width = dimensions.width * fit, height = dimensions.height * fit;
        const float x = (strip.left + strip.right - width) * .5f;
        const float y = (strip.top + strip.bottom - height) * .5f;
        target->DrawBitmap(captured_bar.Get(), RectF(x, y, x + width, y + height));
    } else {
        label(L"Show the taskbar to capture it", strip, 11, 0xd7e0efu,
              DWRITE_FONT_WEIGHT_NORMAL, Align::center);
    }
    const auto mode = std::find_if(std::begin(studio_modes), std::end(studio_modes), [](const auto &item) {
        return item.mode == studio_taskbar.mode;
    });
    const std::wstring material = L"Material preview  \u00b7  " +
        std::wstring(mode != std::end(studio_modes) ? mode->name : L"System default");
    label(material, RectF(left, card.top + 68.f, right, card.top + 88.f),
          11, 0xf5f7fbu, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    // Simulated Windows 11 Taskbar backdrop
    const float tb_alpha = static_cast<float>(studio_taskbar.alpha) / 255.f;
    const unsigned tb_rgb = studio_taskbar.color_rgb;
    if (studio_taskbar.mode == TB_MODE_CLEAR) {
        fill(tb, tb_rgb, 8.f, tb_alpha);
        outline(tb, 0xffffffu, 8.f, 0.14f);
    } else if (studio_taskbar.mode == TB_MODE_OPAQUE) {
        fill(tb, tb_rgb, 8.f);
        outline(tb, is_light_rgb(tb_rgb) ? 0x101624u : 0xffffffu, 8.f, 0.22f);
    } else if (studio_taskbar.mode == TB_MODE_NORMAL) {
        const bool sys_light = !is_dark_theme();
        fill(tb, sys_light ? 0xeef3fau : 0x1b212cu, 8.f, 0.88f);
        outline(tb, sys_light ? 0x9aa9c0u : 0xffffffu, 8.f, 0.24f);
    } else {
        ensure_preview_taskbar_glass(card, tb);
        if (preview_tb_bmp) {
            target->DrawBitmap(preview_tb_bmp.Get(), tb);
        } else {
            fill(tb, tb_rgb, 8.f, studio_taskbar.mode == TB_MODE_LIQUID_GLASS ? std::clamp(tb_alpha, 0.18f, 0.80f) : tb_alpha);
            if (studio_taskbar.mode == TB_MODE_LIQUID_GLASS) {
                wash_rgba(tb, 0xd8f3ffu, 0.14f, 0x70b8ffu, 0.05f, 8.f);
                LiquidGlassConfig tb_cfg{};
                tb_cfg.draw_glare = false;
                tb_cfg.border_alpha = 0.28f;
                tb_cfg.specular_alpha = 0.72f;
                tb_cfg.bottom_glow_alpha = 0.10f;
                draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), tb, 8.f, tb_cfg);
            } else {
                outline(tb, 0xffffffu, 8.f, 0.22f);
            }
        }
        if (studio_taskbar.mode == TB_MODE_LIQUID_GLASS) {
            line(tb.left + 8.f, tb.top + 1.4f, tb.right - 8.f, tb.top + 1.4f, 0xffffffu, 0.35f);
        }
    }

    if (studio_taskbar.show_line)
        line(tb.left + 6.f, tb.top + 1.f, tb.right - 6.f, tb.top + 1.f, tb_rgb, .82f, 2.f);

}

void draw_hue_slider(Rect track, float hue_deg, bool active)
{
    const float w = track.right - track.left;
    const float r = (track.bottom - track.top) * 0.5f;
    const D2D1_GRADIENT_STOP stops[]{
        {0.000f, color(0xff3b30u)},
        {0.167f, color(0xffcc00u)},
        {0.333f, color(0x34c759u)},
        {0.500f, color(0x00c7beu)},
        {0.667f, color(0x007affu)},
        {0.833f, color(0xaf52deu)},
        {1.000f, color(0xff3b30u)}
    };
    ComPtr<ID2D1GradientStopCollection> palette;
    ComPtr<ID2D1LinearGradientBrush> grad;
    if (SUCCEEDED(target->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &palette)) &&
        SUCCEEDED(target->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(track.left, track.top),
                                                D2D1::Point2F(track.right, track.top)),
            palette.Get(), &grad))) {
        target->FillRoundedRectangle(D2D1::RoundedRect(track, r, r), grad.Get());
    } else {
        fill(track, studio_taskbar.color_rgb, r);
    }
    outline(track, 0xffffffu, r, 0.24f);

    const float t = std::clamp(hue_deg / 360.f, 0.f, 1.f);
    const float tx = track.left + t * w;
    const float ty = (track.top + track.bottom) * 0.5f;
    const float thumb_r = active ? 8.f : 6.8f;
    dot(tx, ty, hsv_to_rgb(hue_deg, 0.85f, 0.92f), thumb_r);
    pigment(0xffffffu, 0.95f);
    target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty), thumb_r, thumb_r), brush.Get(), 1.8f);
}

void draw_opacity_slider(Rect track, unsigned alpha, unsigned rgb, bool active)
{
    const float w = track.right - track.left;
    const float r = (track.bottom - track.top) * 0.5f;
    fill(track, is_dark_theme() ? 0x1a2232u : 0xd0d9e6u, r, 0.85f);
    wash_rgba(track, rgb, 0.05f, rgb, 1.0f, r);
    outline(track, 0xffffffu, r, 0.24f);

    const float t = std::clamp(static_cast<float>(alpha) / 255.f, 0.f, 1.f);
    const float tx = track.left + t * w;
    const float ty = (track.top + track.bottom) * 0.5f;
    const float thumb_r = active ? 8.f : 6.8f;
    dot(tx, ty, rgb, thumb_r);
    pigment(0xffffffu, 0.95f);
    target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty), thumb_r, thumb_r), brush.Get(), 1.8f);
}

void draw_taskbar_studio(float width, float height)
{
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();

    if (!studio_loaded) {
        taskbar_load_config(studio_taskbar);
        sync_hsv_from_rgb(studio_taskbar.color_rgb);
        studio_loaded = true;
    }

    const StudioLayout sl = studio_layout_clamped(width, height);
    target->PushAxisAlignedClip(sl.viewport, D2D1_ANTIALIAS_MODE_ALIASED);

    // Header: Title + Scope Bar + Subtitle
    label(L"Taskbar Studio", sl.title_rect, 28, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    label(taskbar_appearance_supported() ? L"Set taskbar appearance, behavior, and DexAura placement." :
          L"Taskbar behavior and accent work on this version of Explorer. Materials are preview only.",
          sl.subtitle_rect, 12, theme.muted);

    // Scope selector pill bar
    if (glass) {
        wash_rgba(sl.scope_bar, 0x0c101au, 0.58f, 0x0a0d16u, 0.68f, 10.f);
        outline(sl.scope_bar, 0xffffffu, 10.f, 0.16f);
    } else {
        fill(sl.scope_bar, theme.surface_bottom, 10.f);
        outline(sl.scope_bar, theme.border, 10.f, 0.45f);
    }
    for (size_t i = 0; i < sl.scope_btns.size(); ++i) {
        const Rect b = sl.scope_btns[i];
        const bool active = (studio_taskbar.scope == studio_scopes[i].scope);
        const bool hov = contains(b, mouse);
        if (active) {
            fill(b, glass ? 0x263452u : theme.control_hover, 7.f, glass ? 0.85f : 1.f);
            outline(b, theme.accent, 7.f, 0.72f);
        } else if (hov) {
            fill(b, theme.control, 7.f, glass ? 0.45f : 0.75f);
        }
        label(studio_scopes[i].label, b, 11, active ? theme.accent : theme.ink,
              DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
    }

    // Live Interactive Preview Card
    draw_taskbar_preview(sl);

    // Row 1 Left: Style & Glass
    surface_card(sl.style_card);
    label(L"Style & Glass", RectF(sl.style_card.left + 16.f, sl.style_card.top + 10.f, sl.style_card.right - 16.f, sl.style_card.top + 32.f),
          14, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    for (size_t i = 0; i < 6; ++i) {
        const Rect btn = sl.style_btns[i];
        const bool active = (studio_taskbar.mode == studio_modes[i].mode);
        const bool hov = contains(btn, mouse);
        if (active) {
            if (glass) {
                wash_rgba(btn, 0x1d2842u, 0.80f, 0x131b2eu, 0.88f, 9.f);
                outline(btn, theme.accent, 9.f, 0.88f, 1.3f);
                line(btn.left + 6.f, btn.top + 1.1f, btn.right - 6.f, btn.top + 1.1f, 0xffffffu, 0.45f);
            } else {
                wash(btn, theme.control_hover, theme.control, 9.f);
                outline(btn, theme.accent, 9.f, 0.90f, 1.3f);
            }
        } else {
            fill(btn, hov ? theme.control_hover : theme.control, 9.f, glass ? (hov ? 0.62f : 0.40f) : (hov ? 0.85f : 0.52f));
            outline(btn, theme.border, 9.f, glass ? 0.25f : 0.42f);
        }
        label(studio_modes[i].name, RectF(btn.left + 6.f, btn.top + 6.f, btn.right - 6.f, btn.top + 24.f),
              11, active ? theme.accent : theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
        label(studio_modes[i].sub, RectF(btn.left + 4.f, btn.top + 23.f, btn.right - 4.f, btn.bottom - 5.f),
              10, active ? theme.ink : theme.muted, DWRITE_FONT_WEIGHT_NORMAL, Align::center);
    }

    draw_studio_toggle_pill(sl.show_line_btn, L"Accent line", studio_taskbar.show_line,
                            contains(sl.show_line_btn, mouse));
    draw_studio_toggle_pill(sl.show_peek_btn, L"Show desktop button",
                            studio_taskbar.show_peek, contains(sl.show_peek_btn, mouse));

    // Row 1 Right: Color Tint & Opacity
    surface_card(sl.color_card);
    label(L"Color Tint & Opacity",
          RectF(sl.color_card.left + 16.f, sl.color_card.top + 10.f, sl.color_card.right - 150.f, sl.color_card.top + 32.f),
          14, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const unsigned pct = static_cast<unsigned>(std::lround(static_cast<float>(studio_taskbar.alpha) * 100.f / 255.f));
    wchar_t hex_buf[36]{};
    swprintf(hex_buf, ARRAYSIZE(hex_buf), L"#%06X%02X (%u%%)",
             studio_taskbar.color_rgb & 0xffffffu, studio_taskbar.alpha & 0xffu, pct);
    label(hex_buf,
          RectF(sl.color_card.right - 165.f, sl.color_card.top + 10.f, sl.color_card.right - 16.f, sl.color_card.top + 32.f),
          11, theme.accent, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::right);

    for (size_t i = 0; i < 8; ++i) {
        const Rect sw = sl.swatch_btns[i];
        const bool active = ((studio_taskbar.color_rgb & 0xffffffu) == (studio_swatches[i].rgb & 0xffffffu));
        const bool hov = contains(sw, mouse);
        fill(sw, hov ? theme.control_hover : theme.control, 7.f, active ? (glass ? 0.78f : 0.95f) : (glass ? 0.42f : 0.55f));
        outline(sw, active ? theme.accent : theme.border, 7.f, active ? 0.90f : 0.32f, active ? 1.3f : 1.f);
        const float mid_y = (sw.top + sw.bottom) * 0.5f;
        const Rect chip = RectF(sw.left + 6.f, mid_y - 6.f, sw.left + 18.f, mid_y + 6.f);
        fill(chip, studio_swatches[i].rgb, 4.f);
        outline(chip, is_light_rgb(studio_swatches[i].rgb) ? 0x101624u : 0xffffffu, 4.f, 0.38f);
        label(studio_swatches[i].name, RectF(sw.left + 22.f, sw.top, sw.right - 4.f, sw.bottom),
              10, active ? theme.accent : theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }

    wchar_t hue_val[20]{};
    swprintf(hue_val, ARRAYSIZE(hue_val), L"%.0f\u00b0", studio_hue);
    label(L"Hue", RectF(sl.hue_track.left, sl.color_card.top + 104.f, sl.hue_track.left + 80.f, sl.color_card.top + 122.f),
          11, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    label(hue_val, RectF(sl.hue_track.right - 60.f, sl.color_card.top + 104.f, sl.hue_track.right, sl.color_card.top + 122.f),
          11, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::right);
    draw_hue_slider(sl.hue_track, studio_hue, studio_drag == StudioDrag::Hue || contains(sl.hue_hit, mouse));

    wchar_t op_val[20]{};
    swprintf(op_val, ARRAYSIZE(op_val), L"%u%%", pct);
    label(L"Opacity", RectF(sl.opacity_track.left, sl.color_card.top + 150.f, sl.opacity_track.left + 80.f, sl.color_card.top + 168.f),
          11, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    label(op_val, RectF(sl.opacity_track.right - 60.f, sl.color_card.top + 150.f, sl.opacity_track.right, sl.color_card.top + 168.f),
          11, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::right);
    draw_opacity_slider(sl.opacity_track, studio_taskbar.alpha, studio_taskbar.color_rgb,
                        studio_drag == StudioDrag::Opacity || contains(sl.opacity_hit, mouse));

    // Row 2 Left: Position & Windows Taskbar
    surface_card(sl.pos_card);
    label(L"Position & Windows Taskbar",
          RectF(sl.pos_card.left + 16.f, sl.pos_card.top + 10.f, sl.pos_card.right - 16.f, sl.pos_card.top + 32.f),
          14, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const wchar_t *pos_row_labels[]{L"Icons", L"Taskbar", L"Search", L"Buttons"};
    for (int r = 0; r < 4; ++r) {
        const float ry = sl.pos_card.top + 38.f + r * 36.f;
        label(pos_row_labels[r], RectF(sl.pos_card.left + 16.f, ry, sl.pos_card.left + 80.f, ry + 28.f),
              12, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }

    draw_studio_toggle_pill(sl.align_btns[0], L"Left", studio_taskbar.alignment == 0, contains(sl.align_btns[0], mouse));
    draw_studio_toggle_pill(sl.align_btns[1], L"Center", studio_taskbar.alignment != 0, contains(sl.align_btns[1], mouse));
    draw_studio_toggle_pill(sl.autohide_btns[0], L"Always Visible", !studio_taskbar.auto_hide, contains(sl.autohide_btns[0], mouse));
    draw_studio_toggle_pill(sl.autohide_btns[1], L"Auto-Hide", studio_taskbar.auto_hide, contains(sl.autohide_btns[1], mouse));
    draw_studio_toggle_pill(sl.search_btns[0], L"Hide", studio_taskbar.search_mode == 0, contains(sl.search_btns[0], mouse));
    draw_studio_toggle_pill(sl.search_btns[1], L"Icon", studio_taskbar.search_mode == 1, contains(sl.search_btns[1], mouse));
    draw_studio_toggle_pill(sl.search_btns[2], L"Box", studio_taskbar.search_mode == 3, contains(sl.search_btns[2], mouse));
    draw_studio_toggle_pill(sl.taskview_btn, L"Task View", studio_taskbar.show_task_view, contains(sl.taskview_btn, mouse));
    draw_studio_toggle_pill(sl.widgets_btn, L"Widgets", studio_taskbar.show_widgets, contains(sl.widgets_btn, mouse));

    // Row 2 Right: DexAura Taskbar Widget
    surface_card(sl.meter_card);
    label(L"DexAura Taskbar Widget",
          RectF(sl.meter_card.left + 16.f, sl.meter_card.top + 10.f, sl.meter_card.right - 16.f, sl.meter_card.top + 32.f),
          14, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    const wchar_t *meter_row_labels[]{L"Position", L"Graph", L"Font Weight"};
    for (int r = 0; r < 3; ++r) {
        const float ry = sl.meter_card.top + 42.f + r * 46.f;
        label(meter_row_labels[r], RectF(sl.meter_card.left + 16.f, ry, sl.meter_card.left + 94.f, ry + 32.f),
              12, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }

    const MeterPlacement placement = settings_meter_placement();
    const bool graph_on = settings_graph_visible() != FALSE;
    const unsigned fw = settings_meter_font_weight();

    draw_studio_toggle_pill(sl.meter_pos_btns[0], L"Taskbar Left", placement.mode == METER_LEFT, contains(sl.meter_pos_btns[0], mouse));
    draw_studio_toggle_pill(sl.meter_pos_btns[1], L"Before Tray", placement.mode == METER_RIGHT, contains(sl.meter_pos_btns[1], mouse));
    draw_studio_toggle_pill(sl.meter_pos_btns[2], L"Custom Drag",
                            placement.mode == METER_MOVABLE || placement.mode == METER_PINNED,
                            contains(sl.meter_pos_btns[2], mouse));

    draw_studio_toggle_pill(sl.meter_graph_btns[0], L"Off", !graph_on, contains(sl.meter_graph_btns[0], mouse));
    draw_studio_toggle_pill(sl.meter_graph_btns[1], L"Subtle Graph", graph_on, contains(sl.meter_graph_btns[1], mouse));

    draw_studio_toggle_pill(sl.meter_weight_btns[0], L"Regular", fw == METER_WEIGHT_REGULAR, contains(sl.meter_weight_btns[0], mouse));
    draw_studio_toggle_pill(sl.meter_weight_btns[1], L"Medium", fw == METER_WEIGHT_MEDIUM, contains(sl.meter_weight_btns[1], mouse));
    draw_studio_toggle_pill(sl.meter_weight_btns[2], L"Semibold", fw == METER_WEIGHT_SEMIBOLD, contains(sl.meter_weight_btns[2], mouse));

    // Bottom Action Card
    surface_card(sl.action_card);
    const bool hov_apply = contains(sl.apply_btn, mouse);
    wash_rgba(sl.apply_btn, hov_apply ? theme.accent : theme.control_hover, glass ? 0.88f : 1.f,
              theme.control, glass ? 0.86f : 1.f, 8.f);
    outline(sl.apply_btn, theme.accent, 8.f, 0.90f, 1.2f);
    line(sl.apply_btn.left + 6.f, sl.apply_btn.top + 1.2f, sl.apply_btn.right - 6.f, sl.apply_btn.top + 1.2f,
         0xffffffu, 0.55f);
    label(L"\u2714  Apply to Taskbar", sl.apply_btn, 12,
          hov_apply ? (is_light_rgb(theme.accent) ? 0x101624u : 0xffffffu) : theme.accent,
          DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);

    const bool hov_reset = contains(sl.reset_btn, mouse);
    fill(sl.reset_btn, hov_reset ? theme.control_hover : theme.control, 8.f, glass ? (hov_reset ? 0.65f : 0.45f) : 0.72f);
    outline(sl.reset_btn, theme.border, 8.f, glass ? 0.28f : 0.45f);
    label(L"Restore", sl.reset_btn, 12, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);

    const std::wstring default_status = taskbar_appearance_supported() && taskbar_appearance_conflict()
        ? L"Another taskbar utility is running. Close it to apply a DexAura material."
        : L"Apply saves taskbar settings. Restore returns settings changed by DexAura.";
    if (studio_status_text == material_pending || studio_status_text == restore_pending) {
        switch (modern_taskbar_state()) {
        case ModernTaskbarState::applied: studio_status_text = L"Taskbar material applied."; break;
        case ModernTaskbarState::idle:
            if (studio_status_text == restore_pending)
                studio_status_text = L"Restored the taskbar settings changed by DexAura.";
            else if (taskbar_appearance_conflict())
                studio_status_text = L"Taskbar material application paused while another utility is active.";
            break;
        case ModernTaskbarState::failed: studio_status_text =
            L"Explorer could not apply the taskbar change. DexAura will retry active materials."; break;
        case ModernTaskbarState::pending: break;
        }
    }
    const std::wstring &status = studio_status_text.empty() ? default_status : studio_status_text;
    label(status, sl.status_rect, 11, studio_status_text.empty() ? theme.muted : theme.accent,
          DWRITE_FONT_WEIGHT_SEMI_BOLD);

    target->PopAxisAlignedClip();

    // Vertical scrollbar indicator when narrow/short window requires scrolling
    if (studio_max_scroll > 0.f) {
        const Rect track = RectF(width - 9.f, sl.viewport.top + 6.f, width - 4.f, sl.viewport.bottom - 6.f);
        const float view_h = sl.viewport.bottom - sl.viewport.top;
        const float total_h = view_h + studio_max_scroll;
        const float track_h = track.bottom - track.top;
        const float thumb_h = (std::max)(24.f, track_h * (view_h / total_h));
        const float thumb_y = track.top + (track_h - thumb_h) * (studio_scroll_y / studio_max_scroll);
        fill(track, theme.control, 2.5f, glass ? 0.45f : 0.75f);
        fill(RectF(track.left, thumb_y, track.right, thumb_y + thumb_h), theme.accent, 2.5f, 0.58f);
    }
}

void update_hue_from_point(const StudioLayout &sl, float x)
{
    const float w = (std::max)(1.f, sl.hue_track.right - sl.hue_track.left);
    const float t = std::clamp((x - sl.hue_track.left) / w, 0.f, 1.f);
    studio_hue = t * 360.f;
    studio_sat = (std::max)(studio_sat, 0.72f);
    studio_val = std::clamp(studio_val, 0.42f, 0.78f);
    studio_taskbar.color_rgb = hsv_to_rgb(studio_hue, studio_sat, studio_val);
    studio_status_text = L"Updated glass tint hue \u2014 click Apply to Taskbar to save.";
}

void update_opacity_from_point(const StudioLayout &sl, float x)
{
    const float w = (std::max)(1.f, sl.opacity_track.right - sl.opacity_track.left);
    const float t = std::clamp((x - sl.opacity_track.left) / w, 0.f, 1.f);
    studio_taskbar.alpha = static_cast<unsigned>(std::lround(t * 255.f));
    studio_status_text = L"Updated taskbar opacity \u2014 click Apply to Taskbar to save.";
}

bool handle_studio_press(HWND window, D2D1_POINT_2F point)
{
    const StudioLayout sl = client_studio_layout();
    if (!contains(sl.viewport, point))
        return false;

    if (contains(sl.hue_hit, point)) {
        studio_drag = StudioDrag::Hue;
        SetCapture(window);
        update_hue_from_point(sl, point.x);
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    if (contains(sl.opacity_hit, point)) {
        studio_drag = StudioDrag::Opacity;
        SetCapture(window);
        update_opacity_from_point(sl, point.x);
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }

    for (size_t i = 0; i < sl.scope_btns.size(); ++i) {
        if (contains(sl.scope_btns[i], point)) {
            const int chosen = studio_scopes[i].scope;
            studio_taskbar.scope = chosen;
            TaskbarConfig reloaded = studio_taskbar;
            if (taskbar_load_config(reloaded)) {
                reloaded.scope = chosen;
                studio_taskbar.mode = reloaded.mode;
                studio_taskbar.alpha = reloaded.alpha;
                studio_taskbar.color_rgb = reloaded.color_rgb;
                sync_hsv_from_rgb(studio_taskbar.color_rgb);
            }
            studio_status_text = std::wstring(L"Editing scope: ") + studio_scopes[i].label + L".";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    for (size_t i = 0; i < 6; ++i) {
        if (contains(sl.style_btns[i], point)) {
            const int m = studio_modes[i].mode;
            studio_taskbar.mode = m;
            if (m == TB_MODE_CLEAR)
                studio_taskbar.alpha = 0;
            else if (m == TB_MODE_OPAQUE)
                studio_taskbar.alpha = 0xffu;
            else if (m == TB_MODE_LIQUID_GLASS && (studio_taskbar.alpha < 0x20u || studio_taskbar.alpha > 0xa0u))
                studio_taskbar.alpha = 0x45u;
            else if (m == TB_MODE_ACRYLIC && (studio_taskbar.alpha < 0x20u || studio_taskbar.alpha == 0xffu))
                studio_taskbar.alpha = 0x60u;
            else if (m == TB_MODE_BLUR && (studio_taskbar.alpha < 0x20u || studio_taskbar.alpha == 0xffu))
                studio_taskbar.alpha = 0x70u;
            studio_status_text = std::wstring(studio_modes[i].name) +
                (!taskbar_appearance_supported() ?
                 L" is available in the material preview." : L" selected. Apply to save.");
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    if (contains(sl.capture_btn, point)) {
        captured_at = 0;
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    if (contains(sl.show_line_btn, point)) {
        studio_taskbar.show_line = !studio_taskbar.show_line;
        studio_status_text = L"Accent line updated in preview. Apply to save.";
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    if (contains(sl.show_peek_btn, point)) {
        studio_taskbar.show_peek = !studio_taskbar.show_peek;
        studio_status_text = studio_taskbar.show_peek ? L"Show desktop button selected." : L"Show desktop button hidden.";
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }

    for (size_t i = 0; i < 8; ++i) {
        if (contains(sl.swatch_btns[i], point)) {
            studio_taskbar.color_rgb = studio_swatches[i].rgb;
            sync_hsv_from_rgb(studio_taskbar.color_rgb);
            if (studio_swatches[i].rgb == 0xdce4f0u && studio_taskbar.alpha < 0x35u)
                studio_taskbar.alpha = 0x55u;
            studio_status_text = std::wstring(L"Selected color tint: ") + studio_swatches[i].name + L".";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    for (size_t i = 0; i < 2; ++i) {
        if (contains(sl.align_btns[i], point)) {
            studio_taskbar.alignment = static_cast<int>(i);
            studio_status_text = i == 0 ? L"Taskbar icons set to Left alignment." : L"Taskbar icons set to Center alignment.";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
        if (contains(sl.autohide_btns[i], point)) {
            studio_taskbar.auto_hide = (i == 1);
            studio_status_text = studio_taskbar.auto_hide ? L"Taskbar Auto-Hide enabled." : L"Taskbar set to Always Visible.";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    constexpr int search_modes[]{0, 1, 3};
    constexpr const wchar_t *search_names[]{L"Hidden", L"Icon Only", L"Search Box"};
    for (size_t i = 0; i < 3; ++i) {
        if (contains(sl.search_btns[i], point)) {
            studio_taskbar.search_mode = search_modes[i];
            studio_status_text = std::wstring(L"Taskbar Search set to ") + search_names[i] + L".";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    if (contains(sl.taskview_btn, point)) {
        studio_taskbar.show_task_view = !studio_taskbar.show_task_view;
        studio_status_text = studio_taskbar.show_task_view ? L"Task View button enabled." : L"Task View button hidden.";
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }
    if (contains(sl.widgets_btn, point)) {
        studio_taskbar.show_widgets = !studio_taskbar.show_widgets;
        studio_status_text = studio_taskbar.show_widgets ? L"Widgets button enabled." : L"Widgets button hidden.";
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }

    constexpr DWORD meter_modes[]{METER_LEFT, METER_RIGHT, METER_MOVABLE};
    constexpr const wchar_t *meter_names[]{L"Taskbar Left", L"Before System Tray", L"Custom Drag"};
    for (size_t i = 0; i < 3; ++i) {
        if (contains(sl.meter_pos_btns[i], point)) {
            auto p = settings_meter_placement();
            p.mode = meter_modes[i];
            if (settings_set_meter_placement(p)) {
                notify_taskbar_overlay();
                studio_status_text = std::wstring(L"DexAura widget moved to: ") + meter_names[i] + L".";
            } else {
                studio_status_text = L"Could not save DexAura placement.";
            }
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    for (size_t i = 0; i < 2; ++i) {
        if (contains(sl.meter_graph_btns[i], point)) {
            const bool want_graph = (i == 1);
            if ((settings_graph_visible() != FALSE) != want_graph) {
                if (settings_toggle_graph())
                    notify_taskbar_overlay();
            }
            studio_status_text = want_graph ? L"DexAura subtle sparkline enabled." : L"DexAura sparkline turned off.";
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    constexpr unsigned meter_weights[]{METER_WEIGHT_REGULAR, METER_WEIGHT_MEDIUM, METER_WEIGHT_SEMIBOLD};
    constexpr const wchar_t *weight_names[]{L"Regular", L"Medium", L"Semibold"};
    for (size_t i = 0; i < 3; ++i) {
        if (contains(sl.meter_weight_btns[i], point)) {
            if (settings_set_meter_font_weight(meter_weights[i])) {
                notify_taskbar_overlay();
                studio_status_text = std::wstring(L"DexAura font weight set to ") + weight_names[i] + L".";
            }
            InvalidateRect(window, nullptr, FALSE);
            return true;
        }
    }

    if (contains(sl.apply_btn, point)) {
        bool widgets_in_settings = false;
        const auto result = taskbar_apply_config(studio_taskbar, widgets_in_settings);
        notify_taskbar_overlay();
        captured_at = 0;
        switch (result) {
        case TaskbarApply::applied:
            studio_status_text = L"Taskbar settings saved.";
            break;
        case TaskbarApply::appearance_pending:
            studio_status_text = material_pending;
            break;
        case TaskbarApply::appearance_unavailable:
            studio_status_text = L"Taskbar settings saved. This material is available in the preview.";
            break;
        case TaskbarApply::appearance_conflict:
            studio_status_text = L"Behavior saved. Close the other taskbar utility to apply this material.";
            break;
        case TaskbarApply::failed:
            studio_status_text = L"Windows could not apply one or more settings.";
            break;
        }
        if (widgets_in_settings) {
            TaskbarConfig applied;
            taskbar_load_config(applied);
            studio_taskbar.show_widgets = applied.show_widgets;
            studio_widgets_external = reinterpret_cast<INT_PTR>(
                ShellExecuteW(window, L"open", L"ms-settings:taskbar", nullptr, nullptr, SW_SHOWNORMAL)) > 32;
            studio_status_text += L" Change Widgets in Windows Settings.";
        }
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }

    if (contains(sl.reset_btn, point)) {
        if (taskbar_restore_settings(studio_taskbar)) {
            sync_hsv_from_rgb(studio_taskbar.color_rgb);
            notify_taskbar_overlay();
            captured_at = 0;
            studio_status_text = modern_taskbar_state() == ModernTaskbarState::pending ?
                restore_pending : L"Restored the taskbar settings changed by DexAura.";
        } else {
            studio_status_text = L"Could not reset taskbar settings.";
        }
        InvalidateRect(window, nullptr, FALSE);
        return true;
    }

    return false;
}

int studio_hover_zone(const StudioLayout &sl, D2D1_POINT_2F point)
{
    if (!contains(sl.viewport, point))
        return -1;
    int id = 300;
    for (const auto &b : sl.scope_btns) { if (contains(b, point)) return id; ++id; }
    for (const auto &b : sl.style_btns) { if (contains(b, point)) return id; ++id; }
    if (contains(sl.capture_btn, point)) return id;
    ++id;
    if (contains(sl.show_line_btn, point)) return id;
    ++id;
    if (contains(sl.show_peek_btn, point)) return id;
    ++id;
    for (const auto &b : sl.swatch_btns) { if (contains(b, point)) return id; ++id; }
    if (contains(sl.hue_hit, point)) return id;
    ++id;
    if (contains(sl.opacity_hit, point)) return id;
    ++id;
    for (const auto &b : sl.align_btns) { if (contains(b, point)) return id; ++id; }
    for (const auto &b : sl.autohide_btns) { if (contains(b, point)) return id; ++id; }
    for (const auto &b : sl.search_btns) { if (contains(b, point)) return id; ++id; }
    if (contains(sl.taskview_btn, point)) return id;
    ++id;
    if (contains(sl.widgets_btn, point)) return id;
    ++id;
    for (const auto &b : sl.meter_pos_btns) { if (contains(b, point)) return id; ++id; }
    for (const auto &b : sl.meter_graph_btns) { if (contains(b, point)) return id; ++id; }
    for (const auto &b : sl.meter_weight_btns) { if (contains(b, point)) return id; ++id; }
    if (contains(sl.apply_btn, point)) return id;
    ++id;
    if (contains(sl.reset_btn, point)) return id;
    return -1;
}

void draw_caption(float width)
{
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();
    const bool dark = is_dark_theme();
    const auto picker = caption_button(width, theme_button);
    const bool picker_hov = contains(picker, mouse);
    fill(picker, picker_hov ? theme.control_hover : theme.control, 10, glass ? (picker_hov ? 0.72f : 0.48f) : 1.f);
    if (glass) {
        outline(picker, 0xffffffu, 10, 0.18f);
        draw_liquid_glass_swatch(RectF(picker.left + 9.f, 12.f, picker.left + 21.f, 24.f));
    } else {
        dot(picker.left + 13.f, 18.f, theme.hero_bottom, 4.f);
    }
    label(L"Theme", RectF(picker.left + 24.f, 5.f, picker.right - 19.f, 31.f),
          12, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    line(picker.right - 16.f, 16.f, picker.right - 12.f, 20.f, theme.accent);
    line(picker.right - 12.f, 20.f, picker.right - 8.f, 16.f, theme.accent);

    for (int i = 1; i <= 3; ++i) {
        const auto box = caption_button(width, i);
        const bool hov = contains(box, mouse);
        if (hov) {
            const unsigned fill_rgb = (i == 3) ? (dark ? 0xc42b1cu : 0xf5c8ceu) : theme.control_hover;
            const float alpha = (i == 3 && dark) ? (caption_press == 3 ? 1.f : 0.90f) : (caption_press == i ? 1.f : .75f);
            fill(box, fill_rgb, 6.f, alpha);
        }
        const float x = (box.left + box.right) * .5f, y = (box.top + box.bottom) * .5f;
        const unsigned glyph = (i == 3 && hov && dark) ? 0xffffffu : theme.ink;
        if (i == 1) {
            line(x - 4, y + 2, x + 4, y + 2, glyph);
        } else if (i == 2) {
            if (IsZoomed(report))
                outline(RectF(x - 2, y - 6, x + 6, y + 2), glyph, 1.1f, .63f);
            outline(RectF(x - 4, y - 4, x + 4, y + 4), glyph, 1.1f, .9f);
        } else {
            line(x - 4, y - 4, x + 4, y + 4, glyph);
            line(x + 4, y - 4, x - 4, y + 4, glyph);
        }
    }
}

LiquidGlassConfig report_glass_config()
{
    LiquidGlassConfig config;
    config.scale = -88.f;
    config.chroma = 6.f;
    config.border = 0.045f;
    config.map_blur = 12.f;
    config.blur = 4.5f;
    config.saturate = 1.25f;
    config.radius = IsZoomed(report) ? 0.f : 18.f;
    config.tint_top = config.tint_bottom = 0x0e1018u;
    config.tint_top_alpha = 0.38f;
    config.tint_bottom_alpha = 0.50f;
    config.draw_glare = false;
    config.border_alpha = 0.18f;
    config.specular_alpha = 0.42f;
    config.bottom_glow_alpha = 0.06f;
    return config;
}

void update_desktop_glass(HWND window)
{
    if (!is_liquid_glass_theme() || !IsWindowVisible(window) || IsIconic(window)) {
        if (desktop_glass) {
            KillTimer(window, glass_timer);
            desktop_glass.reset();
            desktop_frame = {};
            glass_cache_size = {};
        }
        return;
    }
    if (desktop_glass_paused)
        return;
    if (!desktop_glass) {
        desktop_glass = std::make_unique<DesktopGlass>(window);
        last_glass_request = 0;
        if (desktop_glass->live())
            SetTimer(window, glass_timer, 100, nullptr);
    }
    if (!desktop_glass->live())
        return;
    const auto now = GetTickCount64();
    if (now - last_glass_request < 60)
        return;
    RECT area{};
    GetClientRect(window, &area);
    POINT origin{};
    ClientToScreen(window, &origin);
    OffsetRect(&area, origin.x, origin.y);
    last_glass_request = now;
    desktop_glass->request(area, dpi, report_glass_config());
}

void toggle_desktop_glass(HWND window)
{
    if (!is_liquid_glass_theme())
        return;
    desktop_glass_paused = !desktop_glass_paused;
    if (desktop_glass_paused) {
        KillTimer(window, glass_timer);
        if (desktop_glass)
            desktop_glass->take(desktop_frame);
        desktop_glass.reset();
    } else {
        update_desktop_glass(window);
    }
    glass_cache_size = {};
    InvalidateRect(window, nullptr, FALSE);
}

void prepare_liquid_glass_canvas()
{
    if (!surface_pixels || surface_size.cx <= 0 || surface_size.cy <= 0)
        return;

    if (!desktop_frame.pixels.empty()) {
        const auto pixel_count = static_cast<size_t>(surface_size.cx) * surface_size.cy;
        if (glass_cache_size.cx != surface_size.cx || glass_cache_size.cy != surface_size.cy ||
            glass_canvas_cache.size() != pixel_count) {
            BITMAPINFO input{};
            input.bmiHeader = {sizeof(BITMAPINFOHEADER), desktop_frame.width, -desktop_frame.height,
                               1, 32, BI_RGB, 0, 0, 0, 0, 0};
            GdiFlush();
            SetStretchBltMode(surface_dc, HALFTONE);
            StretchDIBits(surface_dc, 0, 0, surface_size.cx, surface_size.cy,
                          0, 0, desktop_frame.width, desktop_frame.height, desktop_frame.pixels.data(),
                          &input, DIB_RGB_COLORS, SRCCOPY);
            GdiFlush();
            glass_canvas_cache.assign(surface_pixels, surface_pixels + pixel_count);
            glass_cache_size = surface_size;
        } else {
            GdiFlush();
            std::memcpy(surface_pixels, glass_canvas_cache.data(), pixel_count * sizeof(DWORD));
        }
        return;
    }

    POINT pos{0, 0};
    ClientToScreen(report, &pos);

    if (!report_backdrop.ready())
        report_backdrop.ensure_wallpaper_monitor(MonitorFromWindow(report, MONITOR_DEFAULTTONEAREST));

    const unsigned cur_theme = settings_theme();
    const bool zoomed = IsZoomed(report) != FALSE;
    const bool has_backdrop = report_backdrop.ready();
    const size_t pixel_count = static_cast<size_t>(surface_size.cx) * static_cast<size_t>(surface_size.cy);

    const bool stale =
        glass_canvas_cache.size() != pixel_count ||
        glass_cache_size.cx != surface_size.cx ||
        glass_cache_size.cy != surface_size.cy ||
        glass_cache_pos.x != pos.x ||
        glass_cache_pos.y != pos.y ||
        glass_cache_theme != cur_theme ||
        glass_cache_zoomed != zoomed ||
        glass_cache_had_backdrop != has_backdrop;

    if (stale) {
        glass_canvas_cache.assign(pixel_count, 0);
        std::vector<DWORD> sampled;
        if (has_backdrop &&
            report_backdrop.sample_region(pos.x, pos.y, surface_size.cx, surface_size.cy, sampled)) {
            const auto win_cfg = report_glass_config();
            const RECT full_px{0, 0, surface_size.cx, surface_size.cy};
            apply_liquid_glass_pixels(
                sampled.data(), surface_size.cx, surface_size.cy,
                glass_canvas_cache.data(), surface_size.cx, surface_size.cy,
                full_px, dpi, win_cfg, false);
        } else {
            for (int y = 0; y < surface_size.cy; ++y) {
                const float t = surface_size.cy > 1 ? static_cast<float>(y) / (surface_size.cy - 1) : 0.f;
                const unsigned r = static_cast<unsigned>(0x10 + (0x0a - 0x10) * t);
                const unsigned g = static_cast<unsigned>(0x13 + (0x0d - 0x13) * t);
                const unsigned b = static_cast<unsigned>(0x1e + (0x16 - 0x1e) * t);
                const DWORD px_val = 0xff000000u | (r << 16) | (g << 8) | b;
                std::fill_n(glass_canvas_cache.data() + static_cast<size_t>(y) * surface_size.cx,
                            surface_size.cx, px_val);
            }
        }
        glass_cache_size = surface_size;
        glass_cache_pos = pos;
        glass_cache_theme = cur_theme;
        glass_cache_zoomed = zoomed;
        glass_cache_had_backdrop = has_backdrop;
    }

    GdiFlush();
    std::memcpy(surface_pixels, glass_canvas_cache.data(), pixel_count * sizeof(DWORD));
}

void restore_liquid_glass_region(const RECT &damage)
{
    if (!surface_pixels || surface_size.cx <= 0 || surface_size.cy <= 0)
        return;
    const size_t pixel_count = static_cast<size_t>(surface_size.cx) * static_cast<size_t>(surface_size.cy);
    if (glass_canvas_cache.size() != pixel_count)
        return;
    const int x0 = std::clamp(static_cast<int>(damage.left), 0, static_cast<int>(surface_size.cx));
    const int x1 = std::clamp(static_cast<int>(damage.right), 0, static_cast<int>(surface_size.cx));
    const int y0 = std::clamp(static_cast<int>(damage.top), 0, static_cast<int>(surface_size.cy));
    const int y1 = std::clamp(static_cast<int>(damage.bottom), 0, static_cast<int>(surface_size.cy));
    if (x1 <= x0 || y1 <= y0)
        return;
    GdiFlush();
    const size_t row_bytes = static_cast<size_t>(x1 - x0) * sizeof(DWORD);
    for (int y = y0; y < y1; ++y) {
        const size_t off = static_cast<size_t>(y) * surface_size.cx + x0;
        std::memcpy(surface_pixels + off, glass_canvas_cache.data() + off, row_bytes);
    }
}

void draw_canvas(float width, float height, bool glass)
{
    const auto &theme = current_theme();
    const float radius = IsZoomed(report) ? 0.f : 18.f;
    const auto surface = RectF(.8f, .8f, width - .8f, height - .8f);

    if (glass) {
        LiquidGlassConfig surf_cfg{};
        const bool has_mouse = mouse.x >= 0.f && mouse.y >= 0.f;
        surf_cfg.draw_glare = has_mouse;
        if (has_mouse) {
            surf_cfg.glare_x = std::clamp(mouse.x / (std::max)(1.f, width), 0.f, 1.f);
            surf_cfg.glare_y = std::clamp(mouse.y / (std::max)(1.f, height), 0.f, 1.f);
        }
        surf_cfg.border_alpha = 0.22f;
        surf_cfg.specular_alpha = 0.44f;
        surf_cfg.bottom_glow_alpha = 0.06f;
        draw_liquid_glass_dressing_d2d(target.Get(), brush.Get(), surface, radius, surf_cfg);
    } else {
        target->Clear(color(theme.canvas_top));
        wash(surface, theme.canvas_top, theme.canvas_bottom, radius);
        if (radius)
            outline(surface, theme.border, radius, .9f);
    }
}

enum class Preference { theme, bytes, bits, regular, medium, semibold, smaller, larger, left, tray, move,
                        pin, graph, refresh_fast, refresh_normal, refresh_slow, daily_limit, startup, motion };
struct PreferenceButton { Preference action; Rect box; bool enabled = true; };
std::vector<PreferenceButton> settings_buttons;
Rect settings_viewport{};
int settings_focus = -1;

void toggle_themes(HWND window);

float settings_scroll_limit(float height)
{
    return (std::max)(0.f, 757.f - height);
}

void scroll_settings(HWND window, float delta)
{
    const auto next = std::clamp(settings_scroll_y + delta, 0.f, settings_scroll_limit(client_layout().height));
    if (next != settings_scroll_y) {
        settings_scroll_y = next;
        InvalidateRect(window, nullptr, FALSE);
    }
}

void draw_settings(float width, float height)
{
    const auto &theme = current_theme();
    constexpr float row_height = 43.f;
    const float content_width = (std::min)(width - sidebar_width - 48.f, 750.f);
    const float left = sidebar_width + (width - sidebar_width - content_width) / 2.f;
    const float right = left + content_width;
    settings_scroll_y = (std::min)(settings_scroll_y, settings_scroll_limit(height));
    settings_viewport = RectF(left - 3.f, title_height + 4.f, right + 3.f, height - 10.f);
    target->PushAxisAlignedClip(settings_viewport, D2D1_ANTIALIAS_MODE_ALIASED);
    settings_buttons.clear();
    float y = 49.f - settings_scroll_y;
    label(L"Settings", RectF(left, y, right, y + 43.f), 32, theme.ink, DWRITE_FONT_WEIGHT_BOLD);
    label(settings_status, RectF(left + 140.f, y + 7.f, right, y + 38.f), 12, theme.accent,
          DWRITE_FONT_WEIGHT_NORMAL, Align::right);
    y += 48.f;
    const auto group = [&](const wchar_t *title, int rows) {
        label(title, RectF(left + 13.f, y, right - 13.f, y + 24.f), 11, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        y += 25.f;
        const auto box = RectF(left, y, right, y + rows * row_height);
        surface_card(box, 13.f);
        for (int i = 1; i < rows; ++i)
            line(left + 15.f, y + i * row_height, right - 1.f, y + i * row_height, theme.border, .85f, .7f);
        y = box.bottom + 12.f;
        return box.top;
    };
    const auto row = [&](float top) { return RectF(left + 3.f, top + 2.f, right - 3.f, top + row_height - 2.f); };
    const auto row_label = [&](const wchar_t *caption, float top, float end) {
        label(caption, RectF(left + 15.f, top, end, top + row_height), 14, theme.ink);
    };
    const auto control = [&](Preference action, Rect box, bool hover_fill) {
        if (hover_fill && contains(settings_viewport, mouse) && contains(box, mouse))
            fill(box, theme.control_hover, 8.f, .65f);
        settings_buttons.push_back({action, box});
    };
    const auto detail = [&](Preference action, const wchar_t *caption, const std::wstring &value, float top) {
        control(action, row(top), true);
        row_label(caption, top, left + content_width * .48f);
        label(value, RectF(left + content_width * .5f, top, right - 34.f, top + row_height),
              13, theme.muted, DWRITE_FONT_WEIGHT_NORMAL, Align::right);
        const float cy = top + row_height / 2.f;
        line(right - 23.f, cy - 4.f, right - 19.f, cy, theme.muted, .85f, 1.4f);
        line(right - 19.f, cy, right - 23.f, cy + 4.f, theme.muted, .85f, 1.4f);
    };
    const auto toggle = [&](Preference action, const wchar_t *caption, bool on, float top) {
        control(action, row(top), true);
        row_label(caption, top, right - 78.f);
        const float cx = right - 37.f, cy = top + row_height / 2.f;
        const auto track = RectF(cx - 20.f, cy - 11.f, cx + 20.f, cy + 11.f);
        fill(track, on ? 0x238546u : blend_rgb(theme.control, theme.muted, 58), 11.f);
        const float thumb = cx + (on ? 9.f : -9.f);
        dot(thumb, cy + .7f, 0x151a24, 8.7f, .2f);
        dot(thumb, cy, 0xffffff, 8.2f);
    };
    struct Segment { Preference action; const wchar_t *caption; };
    const auto segments = [&](const wchar_t *caption, float top, float segment_width,
                              std::initializer_list<Segment> items, Preference selected) {
        const float end = right - 15.f;
        const float start = end - items.size() * segment_width - 4.f;
        const float top_edge = top + 7.f, bottom = top + row_height - 7.f;
        row_label(caption, top, start - 10.f);
        fill(RectF(start, top_edge, end, bottom), theme.control, 8.f);
        float x = start + 2.f;
        for (const auto &item : items) {
            const auto box = RectF(x, top_edge + 2.f, x + segment_width, bottom - 2.f);
            const bool active = item.action == selected;
            control(item.action, box, !active);
            if (active) {
                fill(box, theme.surface_top, 6.f);
                outline(box, theme.accent, 6.f, .55f, .8f);
            }
            label(item.caption, box, 11, active ? theme.ink : theme.muted,
                  active ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, Align::center);
            x += segment_width;
        }
    };

    auto top = group(L"DISPLAY", 2);
    detail(Preference::theme, L"Theme", settings_theme_automatic() ? L"Follow Windows" : theme.name, top);
    segments(L"Network speed", top + row_height, 66.f, {{Preference::bytes, L"MB/s"}, {Preference::bits, L"Mb/s"}},
             settings_speed_units() == SPEED_BYTES ? Preference::bytes : Preference::bits);

    top = group(L"METER TYPOGRAPHY", 3);
    const auto size = settings_meter_font_size(), weight = settings_meter_font_weight();
    segments(L"Font weight", top, 69.f,
             {{Preference::regular, L"Regular"}, {Preference::medium, L"Medium"}, {Preference::semibold, L"Semibold"}},
             weight == METER_WEIGHT_SEMIBOLD ? Preference::semibold : weight == METER_WEIGHT_MEDIUM ?
             Preference::medium : Preference::regular);
    top += row_height;
    row_label(L"Font size", top, right - 150.f);
    const auto stepper = RectF(right - 147.f, top + 7.f, right - 15.f, top + row_height - 7.f);
    fill(stepper, theme.control, 8.f);
    const auto step = [&](Preference action, const wchar_t *symbol, float start, bool enabled) {
        const auto box = RectF(start, stepper.top + 2.f, start + 35.f, stepper.bottom - 2.f);
        if (enabled)
            control(action, box, true);
        else
            settings_buttons.push_back({action, box, false});
        label(symbol, box, 17, enabled ? theme.ink : theme.muted, DWRITE_FONT_WEIGHT_NORMAL,
              Align::center, enabled ? 1.f : .45f);
    };
    step(Preference::smaller, L"−", stepper.left + 2.f, size > METER_FONT_MIN);
    step(Preference::larger, L"+", stepper.right - 37.f, size < METER_FONT_MAX);
    label(std::to_wstring(size) + L" px", RectF(stepper.left + 38.f, stepper.top, stepper.right - 38.f, stepper.bottom),
          12, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
    top += row_height;
    row_label(L"Meter preview", top, right - 185.f);
    const auto weight_sample = weight == METER_WEIGHT_SEMIBOLD ? DWRITE_FONT_WEIGHT_SEMI_BOLD :
        weight == METER_WEIGHT_MEDIUM ? DWRITE_FONT_WEIGHT_MEDIUM : DWRITE_FONT_WEIGHT_NORMAL;
    const auto preview = RectF(right - 147.f, top + 3.f, right - 15.f, top + row_height - 3.f);
    fill(preview, theme.control, 8.f);
    wchar_t down[32]{}, up[32]{};
    settings_format_speed(down, ARRAYSIZE(down), 12400000.0);
    settings_format_speed(up, ARRAYSIZE(up), 1780000.0);
    label(std::wstring(L"↓  ") + down, RectF(preview.left, top + 2.f, preview.right, top + 21.f),
          size, theme.ink, weight_sample, Align::center);
    label(std::wstring(L"↑  ") + up, RectF(preview.left, top + 21.f, preview.right, top + 40.f),
          size, theme.ink, weight_sample, Align::center);

    top = group(L"METER POSITION", 1);
    const auto mode = settings_meter_placement().mode;
    segments(L"Placement", top, 91.f, {{Preference::left, L"Auto left"}, {Preference::tray, L"Auto before tray"},
             {Preference::move, L"Unlock to drag"}, {Preference::pin, L"Pin here"}},
             mode == METER_LEFT ? Preference::left : mode == METER_RIGHT ? Preference::tray :
             mode == METER_MOVABLE ? Preference::move : Preference::pin);

    top = group(L"MONITORING", 2);
    const auto refresh = settings_refresh_seconds();
    segments(L"History refresh", top, 62.f, {{Preference::refresh_fast, L"30 sec"}, {Preference::refresh_normal, L"2 min"},
             {Preference::refresh_slow, L"5 min"}}, refresh == 30 ? Preference::refresh_fast :
             refresh == 120 ? Preference::refresh_normal : Preference::refresh_slow);
    detail(Preference::daily_limit, L"Daily data limit", L"", top + row_height);

    top = group(L"SYSTEM & PERFORMANCE", 3);
    toggle(Preference::startup, L"Start at sign-in", settings_starts_at_sign_in(), top);
    toggle(Preference::graph, L"Meter sparkline", settings_graph_visible(), top + row_height);
    toggle(Preference::motion, L"Interface animations", settings_animations(), top + 2.f * row_height);
    if (settings_focus >= 0 && settings_focus < static_cast<int>(settings_buttons.size()))
        outline(settings_buttons[settings_focus].box, theme.accent, 7.f, 1.f, 1.6f);
    target->PopAxisAlignedClip();
    if (const float maximum = settings_scroll_limit(height); maximum > 0.f) {
        const float travel = settings_viewport.bottom - settings_viewport.top - 62.f;
        const float thumb = settings_viewport.top + travel * settings_scroll_y / maximum;
        fill(RectF(right + 9.f, thumb, right + 12.f, thumb + 62.f), theme.muted, 1.5f, .42f);
    }
}

void apply_preference(HWND window, Preference action)
{
    bool ok = true;
    switch (action) {
    case Preference::theme: toggle_themes(window); return;
    case Preference::bytes: ok = settings_set_speed_units(SPEED_BYTES); break;
    case Preference::bits: ok = settings_set_speed_units(SPEED_BITS); break;
    case Preference::regular: ok = settings_set_meter_font_weight(METER_WEIGHT_REGULAR); break;
    case Preference::medium: ok = settings_set_meter_font_weight(METER_WEIGHT_MEDIUM); break;
    case Preference::semibold: ok = settings_set_meter_font_weight(METER_WEIGHT_SEMIBOLD); break;
    case Preference::smaller: ok = settings_set_meter_font_size((std::max)(unsigned{METER_FONT_MIN}, settings_meter_font_size() - 1)); break;
    case Preference::larger: ok = settings_set_meter_font_size((std::min)(unsigned{METER_FONT_MAX}, settings_meter_font_size() + 1)); break;
    case Preference::left:
    case Preference::tray:
    case Preference::move:
    case Preference::pin: {
        auto placement = settings_meter_placement();
        const auto overlay = FindWindowW(L"NetMeter.TaskbarOverlay", nullptr);
        RECT bounds{};
        if (GetWindowRect(overlay, &bounds)) {
            placement.x = bounds.left;
            placement.y = bounds.top;
        }
        placement.mode = action == Preference::left ? METER_LEFT : action == Preference::tray ?
            METER_RIGHT : action == Preference::move ? METER_MOVABLE : METER_PINNED;
        ok = settings_set_meter_placement(placement);
        break;
    }
    case Preference::graph: ok = settings_toggle_graph(); break;
    case Preference::refresh_fast: ok = settings_set_refresh_seconds(30); break;
    case Preference::refresh_normal: ok = settings_set_refresh_seconds(120); break;
    case Preference::refresh_slow: ok = settings_set_refresh_seconds(300); break;
    case Preference::daily_limit:
        if (settings_edit_daily_limit(window, usage_current_limit()))
            usage_limit_changed();
        return;
    case Preference::startup: ok = settings_toggle_startup(); break;
    case Preference::motion: ok = settings_toggle_animations(); break;
    }
    settings_status = ok ? L"" : L"Windows could not save this preference.";
    animate_tabs = settings_animations() != FALSE;
    if (action == Preference::bytes || action == Preference::bits || action == Preference::motion)
        usage_theme_changed();
    notify_taskbar_overlay();
    InvalidateRect(window, nullptr, FALSE);
}

void handle_preferences(HWND window, D2D1_POINT_2F point)
{
    settings_focus = -1;
    if (!contains(settings_viewport, point))
        return;
    for (const auto &button : settings_buttons) {
        if (button.enabled && contains(button.box, point)) {
            apply_preference(window, button.action);
            return;
        }
    }
}

constexpr UINT_PTR customize_preview_timer = 7;
customize::Page customization_page;
struct CustomizationHit { const customize::Row *row; Rect bounds; };
std::vector<CustomizationHit> customization_hits;
Rect customization_viewport{}, customization_preview{};
float customization_scroll{}, customization_maximum{};
int customization_focus = -1;

bool showing_customization()
{
    return active_section >= NavSection::Terminal && active_section <= NavSection::Fonts;
}

void refresh_customization(HWND window)
{
    switch (active_section) {
    case NavSection::Terminal: customization_page = customize::terminal_page(); break;
    case NavSection::Pointer: customization_page = customize::pointer_page(); break;
    case NavSection::Fonts: customization_page = customize::font_page(); break;
    default: return;
    }
    customization_hits.clear();
    KillTimer(window, customize_preview_timer);
    const auto &preview = customization_page.preview;
    if (active_section == NavSection::Pointer && preview.pointer_frames > 1)
        SetTimer(window, customize_preview_timer, preview.pointer_interval, nullptr);
    else if (active_section == NavSection::Terminal && preview.blink)
        SetTimer(window, customize_preview_timer, 500, nullptr);
}

void draw_cursor_image(Rect box, unsigned background)
{
    const auto &preview = customization_page.preview;
    const auto cursor = customize::pointer_preview(preview.pointer_path);
    if (!cursor) return;
    const int size = px(66.f);
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc || size <= 0) {if (dc) DeleteDC(dc); return;}
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *pixels{};
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (bitmap) {
        const auto old = SelectObject(dc, bitmap);
        std::fill_n(static_cast<DWORD *>(pixels), size * size, background);
        const auto frame = (GetTickCount64() / preview.pointer_interval) % preview.pointer_frames;
        DrawIconEx(dc, 0, 0, cursor, size, size, static_cast<UINT>(frame), nullptr, DI_NORMAL);
        GdiFlush();
        ComPtr<ID2D1Bitmap> image;
        if (SUCCEEDED(target->CreateBitmap(D2D1::SizeU(size, size), pixels, size * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi, dpi), &image)))
            target->DrawBitmap(image.Get(), box);
        SelectObject(dc, old);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
}

void draw_customization_preview(Rect box)
{
    const auto &theme = current_theme();
    const auto &preview = customization_page.preview;
    if (active_section == NavSection::Pointer) {
        surface_card(box, 12.f);
        const auto tile = RectF(box.left + 14.f, box.top + 10.f, box.left + 92.f, box.bottom - 10.f);
        fill(tile, theme.control, 8.f);
        draw_cursor_image(RectF(tile.left + 6.f, tile.top + 6.f, tile.left + 72.f, tile.top + 72.f), theme.control);
        label(L"Cursor preview", RectF(box.left + 109.f, box.top + 20.f, box.right - 15.f, box.top + 43.f), 12, theme.muted);
        label(preview.title, RectF(box.left + 109.f, box.top + 41.f, box.right - 15.f, box.top + 71.f),
              19, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        return;
    }
    const bool terminal = active_section == NavSection::Terminal;
    const auto ink = terminal ? preview.ink : theme.ink;
    if (terminal) {
        fill(box, preview.background, 12.f, preview.opacity / 100.f);
        outline(box, preview.ink, 12.f, .29f);
    } else surface_card(box, 12.f);
    label(preview.title, RectF(box.left + 17.f, box.top + 9.f, box.right - 14.f, box.top + 31.f), 12,
        terminal ? ink : theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const float em = (std::min)(preview.size * 4.f / 3.f, terminal ? 35.f : 45.f);
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(fonts->CreateTextFormat(preview.face.c_str(), nullptr, static_cast<DWRITE_FONT_WEIGHT>(preview.weight),
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, em, L"", &format))) return;
    const float left = box.left + 17.f, top = box.top + 33.f, width = box.right - left - 15.f;
    const auto text = terminal ? L"> " + preview.text + L"\n  Windows Terminal" : preview.text;
    if (terminal) {
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        const float spacing = em * preview.line_height / 100.f;
        format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, spacing, (std::min)(spacing, em * .92f));
    }
    ComPtr<IDWriteTextLayout> text_layout;
    if (FAILED(fonts->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format.Get(), width,
        box.bottom - top - 8.f, &text_layout))) return;
    pigment(ink);
    target->DrawTextLayout(D2D1::Point2F(left, top), text_layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (!terminal || (preview.blink && (GetTickCount64() / 500) % 2)) return;
    DWRITE_HIT_TEST_METRICS cell{};
    FLOAT x{}, y{};
    if (FAILED(text_layout->HitTestTextPosition(static_cast<UINT32>(preview.text.size() + 1), TRUE, &x, &y, &cell)) ||
        x > width - em * .6f) return;
    const float cx = left + x, bottom = top + y + cell.height, cursor_width = em * .6f;
    const auto cursor = preview.cursor_shape;
    if (cursor == L"emptyBox") outline(RectF(cx, bottom - cell.height, cx + cursor_width, bottom), preview.cursor_color, 0, 1);
    else if (cursor == L"filledBox") fill(RectF(cx, bottom - cell.height, cx + cursor_width, bottom), preview.cursor_color);
    else if (cursor == L"vintage") fill(RectF(cx, bottom - cell.height * preview.cursor_height / 100.f, cx + cursor_width, bottom), preview.cursor_color);
    else if (cursor == L"underscore" || cursor == L"doubleUnderscore") {
        fill(RectF(cx, bottom - 2.f, cx + cursor_width, bottom), preview.cursor_color);
        if (cursor == L"doubleUnderscore") fill(RectF(cx, bottom - 5.f, cx + cursor_width, bottom - 3.f), preview.cursor_color);
    } else fill(RectF(cx, bottom - cell.height, cx + 2.f, bottom), preview.cursor_color);
}

void draw_customization(float width, float height)
{
    const auto &theme = current_theme();
    const float page_width = (std::min)(width - sidebar_width - 48.f, 750.f);
    const float left = sidebar_width + (width - sidebar_width - page_width) / 2.f, right = left + page_width;
    label(customization_page.title, RectF(left, 46.f, right, 89.f), 32, theme.ink, DWRITE_FONT_WEIGHT_BOLD);
    label(customization_page.description, RectF(left, 92.f, right, 114.f), 13, theme.muted);
    const bool preview = !customization_page.preview.title.empty();
    customization_preview = preview ? RectF(left, 125.f, right, 224.f) : Rect{};
    if (preview) draw_customization_preview(customization_preview);
    const float notice_top = preview ? 230.f : 124.f;
    if (!customization_page.message.empty())
        label(customization_page.message, RectF(left, notice_top, right, notice_top + 24.f), 12, theme.accent);
    const float body_top = notice_top + 28.f;
    constexpr float row = 40.f, heading = 23.f, gap = 12.f;
    customization_viewport = RectF(left - 2.f, body_top, right + 3.f, height - 12.f);
    float total = 4.f;
    for (const auto &group : customization_page.groups) total += heading + row * group.rows.size() + gap;
    const auto visible = (std::max)(1.f, customization_viewport.bottom - body_top);
    customization_maximum = (std::max)(0.f, total - visible);
    customization_scroll = std::clamp(customization_scroll, 0.f, customization_maximum);
    customization_hits.clear();
    target->PushAxisAlignedClip(customization_viewport, D2D1_ANTIALIAS_MODE_ALIASED);
    float y = body_top + 4.f - customization_scroll;
    for (const auto &group : customization_page.groups) {
        const auto box = RectF(left, y + heading, right, y + heading + group.rows.size() * row);
        if (box.bottom >= body_top && y < customization_viewport.bottom) {
            label(group.title, RectF(left + 13.f, y, right - 13.f, y + heading), 11, theme.muted, DWRITE_FONT_WEIGHT_SEMI_BOLD);
            surface_card(box, 12.f);
        }
        y = box.top;
        for (const auto &item : group.rows) {
            const auto bounds = RectF(left + 3.f, y + 2.f, right - 3.f, y + row - 2.f);
            const auto index = static_cast<int>(customization_hits.size());
            if (item.run) customization_hits.push_back({&item, bounds});
            if (bounds.bottom >= body_top && bounds.top <= customization_viewport.bottom) {
                if (y != box.top) line(left + 16.f, y, right - 2.f, y, theme.border, .82f, .7f);
                if (item.run && contains(customization_viewport, mouse) && contains(bounds, mouse))
                    fill(bounds, theme.control_hover, 7.f, .68f);
                if (item.run && index == customization_focus) outline(bounds, theme.accent, 7.f, .9f, 1.3f);
                const float split = left + page_width * .54f;
                label(item.label, RectF(left + 15.f, y, split, y + row), 14, item.prominent ? theme.accent : theme.ink,
                    item.prominent ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL);
                label(item.value, RectF(split, y, right - (item.run ? 33.f : 15.f), y + row), 12, theme.muted,
                    DWRITE_FONT_WEIGHT_NORMAL, Align::right);
                if (item.run) {
                    const auto middle = y + row * .5f;
                    line(right - 22.f, middle - 4.f, right - 18.f, middle, theme.muted, .85f, 1.3f);
                    line(right - 18.f, middle, right - 22.f, middle + 4.f, theme.muted, .85f, 1.3f);
                }
            }
            y += row;
        }
        y += gap;
    }
    target->PopAxisAlignedClip();
    if (customization_maximum > 0.f) {
        const float thumb = (std::max)(35.f, visible * visible / total);
        const float start = body_top + (visible - thumb) * customization_scroll / customization_maximum;
        fill(RectF(right + 9.f, start, right + 12.f, start + thumb), theme.muted, 1.5f, .44f);
    }
}

int customization_at(D2D1_POINT_2F point)
{
    if (!contains(customization_viewport, point)) return -1;
    for (size_t i = 0; i < customization_hits.size(); ++i)
        if (contains(customization_hits[i].bounds, point)) return static_cast<int>(i);
    return -1;
}

void run_customization(HWND window, int index)
{
    if (index < 0 || static_cast<size_t>(index) >= customization_hits.size()) return;
    const auto hit = customization_hits[index];
    const auto row = *hit.row;
    POINT origin{px(hit.bounds.left + 14.f), px((std::min)(hit.bounds.bottom, customization_viewport.bottom))};
    ClientToScreen(window, &origin);
    customize::activate(window, row, origin);
    refresh_customization(window);
    InvalidateRect(window, nullptr, FALSE);
}

void scroll_customization(HWND window, float distance)
{
    const auto next = std::clamp(customization_scroll + distance, 0.f, customization_maximum);
    if (next != customization_scroll) {
        customization_scroll = next;
        InvalidateRect(window, nullptr, FALSE);
    }
}

void draw()
{
    const auto size = target->GetSize();
    const auto area = layout(size.width, size.height);
    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme();

    if (glass)
        prepare_liquid_glass_canvas();
    target->BeginDraw();
    draw_canvas(size.width, size.height, glass);
    draw_caption(size.width);
    draw_sidebar(size.height);

    if (active_section == NavSection::Dashboard) {
        const float x = area.metrics[0].left;
        label(L"Activity overview", RectF(x, 15 + title_height, area.tabs.left - 10, 62 + title_height), 32,
              theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const auto start = range_start(), end = range_end();
        const bool single_day = range_days() == 1;
        const auto dates = single_day ? date_text(end, L"ddd, MMM d, yyyy") :
            date_text(start, L"MMM d, yyyy") + L" \u2013 " + date_text(end, L"MMM d, yyyy");
        label(dates, RectF(x + 1, 94, history_buttons(area)[0].left - 8, 119), 13, theme.muted);
        const wchar_t *actions[]{L"\u2039", L"\u203a", L"Date range", L"Today"};
        const bool enabled[]{can_step_earlier(), end < visible_day, true, historical_selection()};
        const auto date_buttons = history_buttons(area);
        for (size_t i = 0; i < date_buttons.size(); ++i) {
            const auto button = date_buttons[i];
            if (enabled[i])
                fill(button, contains(button, mouse) ? theme.control_hover : theme.control, 6.f);
            label(actions[i], button, i < 2 ? 17.f : 12.f, enabled[i] ? theme.ink : theme.muted,
                  DWRITE_FONT_WEIGHT_NORMAL, Align::center, enabled[i] ? 1.f : .55f);
        }
        surface_card(area.tabs);
        const auto unit = (area.tabs.right - area.tabs.left - 8) / 3;
        const auto now = GetTickCount64();
        const float active_x = area.tabs.left + 4 +
            unit * static_cast<float>((std::clamp)(tab_motion.at(now), -.035, 2.035));
        const float stretch = tab_motion.active(now) ? 5.f *
            static_cast<float>(std::sin(3.14159265 * (now - tab_motion.began) / tab_motion.duration)) : 0.f;
        const auto lens = RectF(active_x - stretch, area.tabs.top + 4, active_x + unit + stretch, area.tabs.bottom - 4);
        target->PushAxisAlignedClip(area.tabs, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (!custom_start) {
            if (is_liquid_glass_theme())
                wash_rgba(lens, 0x263452u, 0.78f, 0x1a2338u, 0.86f, 14.f);
            else
                wash(lens, theme.control, theme.control_hover, 14.f);
        }
        target->PopAxisAlignedClip();
        for (int i = 0; i < 3; ++i) {
            const float left = area.tabs.left + 4 + unit * i;
            const auto box = RectF(left, area.tabs.top + 4, left + unit, area.tabs.bottom - 4);
            if (period != i && contains(box, mouse))
                fill(box, theme.control, 14, .63f);
            label(period_names[i], box, 13, theme.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD, Align::center);
        }

        const auto &view = selected_view();
        const auto &net = view.network;
        wchar_t days_detail[48] = L"";
        if (days_with_screen)
            swprintf(days_detail, ARRAYSIZE(days_detail), L"~%.2f days", static_cast<double>(screen_ticks) / (24 * hour));
        const bool report_total = net.available && net.end_day == end;
        const auto meter_total = single_day && end == visible_day ? latest_meter_usage() : UsageSnapshot{};
        const bool available = report_total || meter_total.available;
        const auto received = (std::max)(report_total ? net.total.received : 0, meter_total.received);
        const auto sent = (std::max)(report_total ? net.total.sent : 0, meter_total.sent);
        transferred_card(area.metrics[0], available, received, sent,
                         meter_total.estimated && (!report_total || received > net.total.received || sent > net.total.sent));
        metric(area.metrics[1], L"Screen on", days_with_screen ?
               (has_estimates ? L"~" : L"") + format_activity_time(screen_ticks / second) : dash,
               days_detail,
               theme.measured);
        metric(area.metrics[2], L"Time in apps", days_with_apps ? format_activity_time(foreground_ticks / second) : dash,
               !single_day ? std::to_wstring(days_with_apps) + L" of " + std::to_wstring(range_days()) + L" days tracked" :
               L"Tracked by DexAura", theme.accent);
        chart(area.network, false);
        chart(area.screen, true);
        app_table(area);

        const wchar_t *note = meter_total.estimated ? L"~ marks a live estimate between Windows updates." :
            net.partial && !view.loading ? L"Some Windows network totals are unavailable." :
            net.apps_partial && !view.loading ? L"Some app traffic is unavailable for this date range." :
            L"Windows totals may include background traffic.";
        label(note, RectF(x, size.height - 28, size.width - x, size.height - 8), 11, theme.muted);
    } else if (active_section == NavSection::Taskbar) {
        draw_taskbar_studio(size.width, size.height);
    } else if (showing_customization()) {
        draw_customization(size.width, size.height);
    } else {
        draw_settings(size.width, size.height);
    }
}

void release_target()
{
    for (auto &entry : icons)
        entry.second.image.Reset();
    brand_wordmark.Reset();
    preview_wp_bmp.Reset();
    preview_tb_bmp.Reset();
    have_frame = false;
    captured_bar.Reset();
    captured_at = 0;
    brush.Reset();
    target.Reset();
}

void release_buffer()
{
    have_frame = false;
    surface_pixels = nullptr;
    if (surface_dc) {
        if (surface_previous)
            SelectObject(surface_dc, surface_previous);
        if (surface_bitmap)
            DeleteObject(surface_bitmap);
        DeleteDC(surface_dc);
    }
    surface_dc = nullptr;
    surface_bitmap = nullptr;
    surface_previous = nullptr;
    surface_size = {};
}

bool prepare_target(HWND window)
{
    RECT area{};
    GetClientRect(window, &area);
    if (!area.right || !area.bottom)
        return false;
    if (area.right != surface_size.cx || area.bottom != surface_size.cy) {
        release_buffer();
        surface_dc = CreateCompatibleDC(nullptr);
        if (!surface_dc)
            return false;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = area.right;
        info.bmiHeader.biHeight = -area.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void *pixels = nullptr;
        surface_bitmap = CreateDIBSection(surface_dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!surface_bitmap) {
            release_buffer();
            return false;
        }
        surface_pixels = static_cast<DWORD *>(pixels);
        surface_previous = SelectObject(surface_dc, surface_bitmap);
        surface_size = {area.right, area.bottom};
    }
    if (!target) {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi), static_cast<float>(dpi));
        if (FAILED(graphics->CreateDCRenderTarget(&properties, &target)) ||
            FAILED(target->CreateSolidColorBrush(color(current_theme().ink), &brush))) {
            release_target();
            return false;
        }
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const auto module = GetModuleHandleW(nullptr);
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(DEXAURA_WORDMARK), RT_RCDATA);
        if (resource && SizeofResource(module, resource) == DEXAURA_WORDMARK_WIDTH * DEXAURA_WORDMARK_HEIGHT) {
            if (const auto *pixels = LockResource(LoadResource(module, resource))) {
                target->CreateBitmap(D2D1::SizeU(DEXAURA_WORDMARK_WIDTH, DEXAURA_WORDMARK_HEIGHT), pixels,
                    DEXAURA_WORDMARK_WIDTH, D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &brand_wordmark);
            }
        }
    }
    return true;
}

void update_window_shape(HWND window, bool maximized)
{
    apply_dwm_rounded_corners(window, maximized);
    RECT bounds{};
    GetClientRect(window, &bounds);
    const int radius = maximized ? 0 : px(18);
    if (region_size.cx == bounds.right && region_size.cy == bounds.bottom && region_radius == radius)
        return;
    region_size = {bounds.right, bounds.bottom};
    region_radius = radius;
    if (!radius) {
        SetWindowRgn(window, nullptr, TRUE);
        return;
    }
    if (HRGN region = CreateRoundRectRgn(0, 0, bounds.right + 1, bounds.bottom + 1, 2 * radius, 2 * radius))
        if (!SetWindowRgn(window, region, TRUE))
            DeleteObject(region);
}

void switch_section(HWND window, NavSection next)
{
    if (active_section == next)
        return;
    if (active_section == NavSection::Pointer) customize::close_pointer_preview();
    KillTimer(window, customize_preview_timer);
    active_section = next;
    customization_scroll = 0;
    customization_focus = -1;
    if (showing_customization()) refresh_customization(window);
    if (next == NavSection::Dashboard) {
        KillTimer(window, studio_preview_timer);
        if (search_edit) {
            place_search(client_layout());
            ShowWindow(search_edit, SW_SHOW);
        }
        refresh_network();
        refresh_activity();
    } else {
        if (search_edit)
            ShowWindow(search_edit, SW_HIDE);
        KillTimer(window, studio_preview_timer);
        if (next == NavSection::Taskbar && !studio_loaded) {
            taskbar_load_config(studio_taskbar);
            sync_hsv_from_rgb(studio_taskbar.color_rgb);
            studio_loaded = true;
        }
        if (next == NavSection::Taskbar)
            SetTimer(window, studio_preview_timer, 5000, nullptr);
    }
    InvalidateRect(window, nullptr, FALSE);
}

void toggle_themes(HWND window)
{
    palette_menu = !palette_menu;
    theme_focus = settings_theme_automatic() ? theme_count : settings_theme();
    InvalidateRect(window, nullptr, FALSE);
}

void choose_theme(HWND window, unsigned index)
{
    palette_menu = false;
    if (index == backdrop_choice) {
        toggle_desktop_glass(window);
        return;
    }
    const bool ok = (index == follow_windows_choice)
        ? (settings_theme_automatic() || settings_toggle_theme_automatic())
        : settings_set_theme(index);
    if (ok) {
        if (is_liquid_glass_theme()) {
            if (!report_backdrop.ready())
                report_backdrop.ensure_wallpaper_monitor(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
        } else {
            desktop_glass_paused = false;
            report_backdrop.invalidate();
            std::vector<DWORD>().swap(glass_canvas_cache);
        }
        glass_cache_size = {};
        update_desktop_glass(window);
        usage_theme_changed();
        HWND overlay = FindWindowW(L"NetMeter.TaskbarOverlay", nullptr);
        if (overlay)
            PostMessageW(overlay, WM_THEMECHANGED, 0, 0);
    } else {
        MessageBoxW(window, L"Windows could not save the color.", L"DexAura", MB_OK | MB_ICONWARNING);
    }
    if (search_edit)
        InvalidateRect(search_edit, nullptr, TRUE);
    InvalidateRect(window, nullptr, FALSE);
}

LRESULT hit_test(HWND window, LPARAM location)
{
    POINT point{GET_X_LPARAM(location), GET_Y_LPARAM(location)};
    ScreenToClient(window, &point);
    RECT bounds{};
    GetClientRect(window, &bounds);
    const int resize = px(6);
    if (!IsZoomed(window)) {
        const bool left = point.x < resize, right = point.x >= bounds.right - resize;
        const bool top = point.y < resize, bottom = point.y >= bounds.bottom - resize;
        if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
        if (left || right) return left ? HTLEFT : HTRIGHT;
    }
    const auto location_dip = D2D1::Point2F(dip(point.x), dip(point.y));
    return point.y < px(title_height) && !contains(logo_bounds(), location_dip) &&
           !caption_at(dip(bounds.right), location_dip) ? HTCAPTION : HTCLIENT;
}

void scroll(int distance)
{
    const auto area = client_layout();
    first_row += distance;
    limit_scroll(area);
    last_scroll = GetTickCount64();
    invalidate_list(report, area);
}

bool toggle_group_at(HWND window, const Layout &area, D2D1_POINT_2F point)
{
    if (!app_query.empty() || !contains(area.list, point) || point.x >= area.stops[1])
        return false;
    const auto index = first_row + static_cast<size_t>((point.y - area.list.top) / row_height);
    if (index >= rows.size() || rows[index]->children.empty())
        return false;
    const auto &key = rows[index]->key;
    if (!expanded.erase(key))
        expanded.try_emplace(key, true);
    flatten_rows();
    invalidate_list(window, area);
    return true;
}

void enable_app_limits(HWND window)
{
    if (quota_setup || app_limits_ready())
        return;
    quota_setup = install_live_collector(window);
    if (quota_setup) {
        quota_setup_deadline = GetTickCount64() + 10000;
        SetTimer(window, setup_timer, 250, nullptr);
    } else if (GetLastError() != ERROR_CANCELLED) {
        MessageBoxW(window, L"Windows could not start the app limit setup.", L"DexAura", MB_OK | MB_ICONWARNING);
    }
}

void edit_app_limit(HWND window, AppUsage app, POINT point)
{
    enum { edit = 1, allow, resume, remove, enable };
    auto settings = read_app_quotas();
    auto *limit = find_app_quota(settings, app.identity.c_str());
    UINT command = edit;
    if (limit) {
        HMENU menu = CreatePopupMenu();
        if (!menu)
            return;
        AppendMenuW(menu, MF_STRING, edit, L"Change daily limit\u2026");
        if (!app_limits_ready())
            AppendMenuW(menu, MF_STRING, enable, L"Enable enforcement\u2026");
        AppendMenuW(menu, MF_STRING, limit->allowed_day == quota_day() ? resume : allow,
                    limit->allowed_day == quota_day() ? L"Resume blocking" : L"Allow until midnight");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, remove, L"Remove daily limit");
        command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
        DestroyMenu(menu);
    }
    if (!command)
        return;
    if (command == enable) {
        enable_app_limits(window);
    } else {
        if (command == edit) {
            if (!limit && settings.count >= quota_slots) {
                MessageBoxW(window, L"Remove an existing limit before adding another.", L"DexAura", MB_OK);
                return;
            }
            const auto value = prompt_app_quota(window, app.name, limit ? limit->limit : 0);
            if (!value)
                return;
            if (!limit) {
                limit = &settings.entries[settings.count++];
                wcscpy(limit->identity, app.identity.c_str());
                wcsncpy(limit->name, app.name.c_str(), ARRAYSIZE(limit->name) - 1);
                limit->package = app.package;
                const auto &today = views[0].network;
                if (today.local_day == quota_day()) {
                    const auto found = std::find_if(today.apps.begin(), today.apps.end(), [&](const auto &item) {
                        return _wcsicmp(item.identity.c_str(), app.identity.c_str()) == 0;
                    });
                    if (found != today.apps.end()) {
                        limit->initial_day = today.local_day;
                        limit->initial_received = found->received;
                        limit->initial_sent = found->sent;
                    }
                }
            }
            limit->limit = value;
        } else if (command == remove) {
            --settings.count;
            std::move(limit + 1, settings.entries + settings.count + 1, limit);
            settings.entries[settings.count] = {};
        } else {
            limit->allowed_day = command == allow ? quota_day() : 0;
        }
        if (RegSetKeyValueW(HKEY_CURRENT_USER, quota_key, quota_config, REG_BINARY,
                            &settings, sizeof(settings)) != ERROR_SUCCESS) {
            MessageBoxW(window, L"Windows could not save the app limit.", L"DexAura", MB_OK | MB_ICONWARNING);
            return;
        }
        if (command == edit)
            enable_app_limits(window);
    }
    refresh_activity();
}

bool app_limit_at(HWND window, const Layout &area, D2D1_POINT_2F point, bool full_row)
{
    if (!contains(area.list, point))
        return false;
    const auto index = first_row + static_cast<size_t>((point.y - area.list.top) / row_height);
    if (index >= rows.size() || rows[index]->limit.empty())
        return false;
    const auto button = quota_button(area, area.list.top + (index - first_row) * row_height);
    if (!full_row && !contains(button, point))
        return false;
    POINT screen{px(point.x), px(point.y)};
    ClientToScreen(window, &screen);
    edit_app_limit(window, rows[index]->app, screen);
    return true;
}

LRESULT CALLBACK search_keys(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR)
{
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        PostMessageW(GetParent(edit), WM_KEYDOWN, VK_ESCAPE, 0);
        return 0;
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

void update_search_font()
{
    if (!search_edit)
        return;
    const HFONT next = CreateFontW(-px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!next)
        return;
    SendMessageW(search_edit, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
    if (search_font)
        DeleteObject(search_font);
    search_font = next;
}

void toggle_search(HWND window)
{
    if (search_edit) {
        DestroyWindow(search_edit);
        search_edit = nullptr;
        app_query.clear();
        first_row = 0;
        flatten_rows();
        SetFocus(window);
    } else {
        search_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                     0, 0, 1, 1, window, reinterpret_cast<HMENU>(search_id),
                                     GetModuleHandleW(nullptr), nullptr);
        if (!search_edit)
            return;
        update_search_font();
        SendMessageW(search_edit, EM_SETLIMITTEXT, 150, 0);
        SendMessageW(search_edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search apps"));
        SetWindowSubclass(search_edit, search_keys, 1, 0);
        place_search(client_layout());
        SetFocus(search_edit);
    }
    InvalidateRect(window, nullptr, FALSE);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CREATE: {
        report = window;
        dpi = GetDpiForWindow(window);
        icon_loader = std::make_unique<ReportIconLoader>(window);
        apply_dwm_rounded_corners(window, false);
        animate_tabs = settings_animations() != FALSE;
        SetTimer(window, 1, 2500, nullptr);
        return 0;
    }
    case WM_NCCALCSIZE:
    case WM_NCPAINT:
        return 0;
    case WM_NCACTIVATE:
        return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE && studio_widgets_external) {
            studio_widgets_external = false;
            TaskbarConfig applied;
            taskbar_load_config(applied);
            studio_taskbar.show_widgets = applied.show_widgets;
            captured_at = 0;
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_NCHITTEST:
        return hit_test(window, lparam);
    case WM_ENTERSIZEMOVE:
        window_drag = true;
        return 0;
    case WM_EXITSIZEMOVE:
        window_drag = false;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_MOVE:
        update_desktop_glass(window);
        if (is_liquid_glass_theme() && IsWindowVisible(window) &&
            (!desktop_glass || !desktop_glass->live()))
            InvalidateRect(window, nullptr, FALSE);
        return 0;
    case desktop_glass_ready:
        if (desktop_glass && desktop_glass->take(desktop_frame)) {
            glass_cache_size = {};
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_KILLFOCUS:
        if (palette_menu) {
            palette_menu = false;
            InvalidateRect(window, nullptr, FALSE);
        }
        break;
    case WM_GETMINMAXINFO: {
        auto *limits = reinterpret_cast<MINMAXINFO *>(lparam);
        limits->ptMinTrackSize.x = px(770);
        limits->ptMinTrackSize.y = px(605);
        MONITORINFO monitor{sizeof(monitor), {}, {}, 0};
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto &work = monitor.rcWork;
            limits->ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
            limits->ptMaxSize = {work.right - work.left, work.bottom - work.top};
            limits->ptMinTrackSize.x = (std::min)(limits->ptMinTrackSize.x, limits->ptMaxSize.x);
            limits->ptMinTrackSize.y = (std::min)(limits->ptMinTrackSize.y, limits->ptMaxSize.y);
            limits->ptMaxTrackSize.x = limits->ptMaxSize.x;
            limits->ptMaxTrackSize.y = limits->ptMaxSize.y;
        }
        return 0;
    }
    case WM_SIZE:
        update_desktop_glass(window);
        if (wparam != SIZE_MINIMIZED) {
            update_window_shape(window, wparam == SIZE_MAXIMIZED);
            place_search(client_layout());
            limit_scroll(client_layout());
            if (active_section == NavSection::Taskbar)
                (void)client_studio_layout();
            InvalidateRect(window, nullptr, FALSE);
        } else {
            release_buffer();
        }
        return 0;
    case WM_DPICHANGED: {
        dpi = HIWORD(wparam);
        release_target();
        glass_cache_size = {};
        preview_wallpaper.invalidate();
        icons.clear();
        icon_loader = std::make_unique<ReportIconLoader>(window);
        auto position = *reinterpret_cast<const RECT *>(lparam);
        LONG width = position.right - position.left, height = position.bottom - position.top;
        MONITORINFO monitor{sizeof(monitor), {}, {}, 0};
        if (GetMonitorInfoW(MonitorFromRect(&position, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto &work = monitor.rcWork;
            width = (std::min)(width, work.right - work.left);
            height = (std::min)(height, work.bottom - work.top);
            position.left = std::clamp(position.left, work.left, work.right - width);
            position.top = std::clamp(position.top, work.top, work.bottom - height);
        }
        update_search_font();
        SetWindowPos(window, nullptr, position.left, position.top, width, height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_TIMER:
        if (wparam == customize_preview_timer) {
            if (showing_customization() && IsWindowVisible(window) && !IsIconic(window) && GetForegroundWindow() == window) {
                const RECT dirty{px(customization_preview.left), px(customization_preview.top),
                    px(customization_preview.right), px(customization_preview.bottom)};
                InvalidateRect(window, &dirty, FALSE);
            }
            return 0;
        }
        if (wparam == nav_tip_timer) {
            KillTimer(window, nav_tip_timer);
            nav_tip = nav_hover >= 0;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == glass_timer) {
            update_desktop_glass(window);
            return 0;
        }
        if (wparam == setup_timer) {
            DWORD code = 0;
            const bool failed = quota_setup && WaitForSingleObject(quota_setup, 0) == WAIT_OBJECT_0 &&
                                GetExitCodeProcess(quota_setup, &code) && code;
            if (app_limits_ready() || failed || GetTickCount64() >= quota_setup_deadline) {
                if (quota_setup)
                    CloseHandle(quota_setup);
                quota_setup = nullptr;
                KillTimer(window, setup_timer);
                refresh_activity();
                if (failed) {
                    wchar_t msg[100]{};
                    swprintf(msg, ARRAYSIZE(msg), L"Windows could not enable enforcement (0x%08lx).", code);
                    MessageBoxW(window, msg, L"DexAura", MB_OK | MB_ICONWARNING);
                }
            }
            return 0;
        }
        if (wparam == tabs_timer) {
            if (!tab_motion.active(GetTickCount64()))
                KillTimer(window, tabs_timer);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == studio_preview_timer) {
            if (!IsIconic(window) && IsWindowVisible(window) && active_section == NavSection::Taskbar) {
                captured_at = 0;
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        }
        if (IsWindowVisible(window) && !IsIconic(window) && active_section == NavSection::Dashboard) {
            refresh_network();
            if (visible_day != usage_local_day() ||
                (range_end() == visible_day && GetTickCount64() - last_scroll > 250))
                refresh_activity();
        }
        return 0;
    case daily_apps_ready: {
        std::unique_ptr<DailyAppsSnapshot> result(reinterpret_cast<DailyAppsSnapshot *>(lparam));
        auto update = [&](View &view) {
            if (!view.request_id || view.request_id != result->request_id)
                return false;
            view.loading = result->provisional;
            auto &current = view.network;
            const bool same_range = current.end_day == result->end_day && current.days == result->days;
            if (!same_range)
                current = {};

            if (result->apps_available) {
                if (!result->apps_partial) {
                    current.apps = std::move(result->apps);
                    current.apps_partial = false;
                } else if (!result->apps.empty()) {
                    std::unordered_map<std::wstring, size_t> by_identity;
                    by_identity.reserve(current.apps.size());
                    for (size_t i = 0; i < current.apps.size(); ++i)
                        by_identity.try_emplace(app_identity_key(current.apps[i].identity), i);
                    for (auto &app : result->apps) {
                        const auto [pos, added] = by_identity.try_emplace(
                            app_identity_key(app.identity), current.apps.size());
                        if (added) {
                            current.apps.push_back(std::move(app));
                        } else {
                            auto &prior = current.apps[pos->second];
                            prior.sent = (std::max)(prior.sent, app.sent);
                            prior.received = (std::max)(prior.received, app.received);
                        }
                    }
                }
                current.apps_available = true;
                if (result->parents)
                    current.parents = std::move(result->parents);
            }

            if ((result->available && (!current.available || !result->partial || current.partial)) ||
                !current.available) {
                current.available = result->available;
                current.partial = result->partial;
                current.total = result->total;
            }
            if (result->available && !result->timeline.empty()) {
                if (!result->chart_partial || current.timeline.empty() ||
                    current.timeline.size() != result->timeline.size() ||
                    current.days_per_bin != result->days_per_bin) {
                    current.chart_partial = result->chart_partial;
                    current.timeline = std::move(result->timeline);
                    current.recorded = std::move(result->recorded);
                    current.days_per_bin = result->days_per_bin;
                } else {
                    for (size_t i = 0; i < result->recorded.size(); ++i) {
                        if (!result->recorded[i])
                            continue;
                        auto &cached = current.timeline[i];
                        const auto fresh = result->timeline[i];
                        cached.received = (std::max)(cached.received, fresh.received);
                        cached.sent = (std::max)(cached.sent, fresh.sent);
                        current.recorded[i] = true;
                    }
                }
            }
            current.local_day = result->local_day;
            current.end_day = result->end_day;
            current.days = result->days;
            current.request_id = result->request_id;
            current.provisional = result->provisional;
            if (&view == &selected_view() && active_section == NavSection::Dashboard) {
                app_parents = view.network.parents;
                refresh_activity();
            }
            return true;
        };
        if (result->local_day == usage_local_day()) {
            if (!update(historic_view))
                for (auto &view : views)
                    if (update(view))
                        break;
        }
        return 0;
    }
    case report_icons_ready:
        if (icon_loader) {
            auto incoming = icon_loader->take(wparam);
            if (!incoming.empty()) {
                if (icons.size() > 220)
                    icons.clear();
                for (auto &asset : incoming) {
                    auto key = std::move(asset.key);
                    icons.insert_or_assign(std::move(key), AppIcon{std::move(asset), {}});
                }
                if (active_section == NavSection::Dashboard)
                    invalidate_list(window, client_layout());
            }
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        if (!IsIconic(window) && prepare_target(window)) {
            const auto area = layout(dip(surface_size.cx), dip(surface_size.cy));
            const auto inside = [&](const RECT &bounds) {
                return paint.rcPaint.left >= bounds.left && paint.rcPaint.right <= bounds.right &&
                       paint.rcPaint.top >= bounds.top && paint.rcPaint.bottom <= bounds.bottom;
            };
            const RECT list = list_damage(area), today = sidebar_today_damage(area);
            const bool partial = active_section == NavSection::Dashboard && !palette_menu && !window_drag &&
                have_frame && !IsRectEmpty(&paint.rcPaint);
            const bool list_only = partial && inside(list);
            const bool sidebar_only = partial && inside(today);
            const RECT full{0, 0, surface_size.cx, surface_size.cy};
            const auto &bounds = list_only ? list : sidebar_only ? today : full;
            const bool glass = is_liquid_glass_theme();
            if ((list_only || sidebar_only) && glass)
                restore_liquid_glass_region(bounds);
            HRESULT result = target->BindDC(surface_dc, &bounds);
            if (SUCCEEDED(result)) {
                target->SetTransform(D2D1::Matrix3x2F::Translation(-dip(bounds.left), -dip(bounds.top)));
                if (list_only) {
                    target->BeginDraw();
                    app_table(area, true);
                } else if (sidebar_only) {
                    target->BeginDraw();
                    draw_canvas(area.width, area.height, glass);
                    draw_sidebar(area.height);
                } else {
                    draw();
                }
                result = target->EndDraw();
            }
            if (SUCCEEDED(result) && !list_only && !sidebar_only && palette_menu) {
                const float logical_w = target->GetSize().width;
                const bool glass_ok = apply_theme_menu_glass_backdrop(logical_w);
                result = target->BindDC(surface_dc, &full);
                if (SUCCEEDED(result)) {
                    target->SetTransform(D2D1::Matrix3x2F::Identity());
                    target->BeginDraw();
                    draw_theme_menu(logical_w, glass_ok);
                    result = target->EndDraw();
                }
            }
            if (SUCCEEDED(result)) {
                have_frame = true;
                BitBlt(paint.hdc, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                       surface_dc, bounds.left, bounds.top, SRCCOPY);
                request_visible_icons(area);
            } else if (result == D2DERR_RECREATE_TARGET) {
                release_target();
                InvalidateRect(window, nullptr, FALSE);
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_COMMAND:
        if (LOWORD(wparam) == search_id && HIWORD(wparam) == EN_CHANGE && search_edit) {
            wchar_t query[160]{};
            GetWindowTextW(search_edit, query, ARRAYSIZE(query));
            app_query = app_identity_key(query);
            first_row = 0;
            flatten_rows();
            InvalidateRect(window, nullptr, FALSE);
        } else if (!lparam) {
            if (IsWindowVisible(window))
                InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lparam) == search_edit) {
            const auto &theme = current_theme();
            const auto rgb = [](unsigned x) { return RGB(x >> 16, x >> 8, x); };
            const auto dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, rgb(theme.ink));
            SetBkColor(dc, rgb(theme.control));
            SetDCBrushColor(dc, rgb(theme.control));
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_PRINT:
    case WM_PRINTCLIENT:
        if (have_frame)
            BitBlt(reinterpret_cast<HDC>(wparam), 0, 0, surface_size.cx, surface_size.cy,
                   surface_dc, 0, 0, SRCCOPY);
        return 0;
    case WM_MOUSEMOVE: {
        const auto previous = mouse;
        mouse = D2D1::Point2F(dip(GET_X_LPARAM(lparam)), dip(GET_Y_LPARAM(lparam)));
        if (!tracking_mouse) {
            TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
            tracking_mouse = TrackMouseEvent(&event) != FALSE;
        }
        if (studio_drag != StudioDrag::None && active_section == NavSection::Taskbar) {
            const StudioLayout sl = client_studio_layout();
            if (studio_drag == StudioDrag::Hue)
                update_hue_from_point(sl, mouse.x);
            else
                update_opacity_from_point(sl, mouse.x);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        const int nav = nav_at(mouse);
        if (nav_hover != nav) {
            nav_hover = nav;
            nav_tip = false;
            KillTimer(window, nav_tip_timer);
            if (nav >= 0)
                SetTimer(window, nav_tip_timer, 650, nullptr);
        }
        const auto area = client_layout();
        const StudioLayout sl = active_section == NavSection::Taskbar ? client_studio_layout() : StudioLayout{};
        const auto hover_zone = [&](D2D1_POINT_2F point) -> int {
            if (point.x < 0.f || point.y < 0.f)
                return -1;
            const float width = area.width;
            if (const int option = theme_at(width, point); option >= 0)
                return 200 + option;
            if (const int item = nav_at(point); item >= 0) return 1001 + item;
            if (contains(logo_bounds(), point)) return 1000;
            if (int control = caption_at(width, point))
                return 3 + control;
            if (active_section == NavSection::Taskbar)
                return studio_hover_zone(sl, point);
            if (showing_customization()) {
                const int item = customization_at(point);
                return item < 0 ? -1 : 1200 + item;
            }
            if (active_section == NavSection::Settings) {
                if (!contains(settings_viewport, point))
                    return -1;
                for (const auto &button : settings_buttons)
                    if (button.enabled && contains(button.box, point))
                        return 1100 + static_cast<int>(button.action);
                return -1;
            }
            const auto date_buttons = history_buttons(area);
            for (size_t i = 0; i < date_buttons.size(); ++i)
                if (contains(date_buttons[i], point)) return 260 + static_cast<int>(i);
            if (contains(search_button(area), point)) return 250;
            const auto network = chart_bounds(area.network), screen = chart_bounds(area.screen);
            const auto bin = [&](Rect box) {
                return static_cast<int>((point.x - box.left) * screen_bins.size() / (box.right - box.left));
            };
            if (contains(network, point)) return 10 + bin(network);
            if (contains(screen, point)) return 50 + bin(screen);
            if (contains(area.list, point)) {
                const int row = static_cast<int>((point.y - area.list.top) / row_height);
                const size_t idx = static_cast<size_t>(first_row + row);
                const bool in_quota = idx < rows.size() && !rows[idx]->limit.empty() &&
                    contains(quota_button(area, area.list.top + row * row_height), point);
                return 10000 + row * 2 + (in_quota ? 1 : 0);
            }
            if (contains(area.tabs, point))
                return static_cast<int>((point.x - area.tabs.left) * 3 / (area.tabs.right - area.tabs.left));
            return -1;
        };
        const int current = hover_zone(mouse), before = hover_zone(previous);
        if (current != before) {
            if (active_section == NavSection::Dashboard && !is_liquid_glass_theme() &&
                (contains(area.list, mouse) || contains(area.list, previous)) &&
                (current < 10000 || contains(area.list, mouse)) &&
                (before < 10000 || contains(area.list, previous)))
                invalidate_list(window, area);
            else
                InvalidateRect(window, nullptr, FALSE);
            last_glare_mouse = mouse;
        } else if (is_liquid_glass_theme() &&
                   (std::fabs(mouse.x - last_glare_mouse.x) >= 3.f ||
                    std::fabs(mouse.y - last_glare_mouse.y) >= 3.f)) {
            last_glare_mouse = mouse;
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        KillTimer(window, nav_tip_timer);
        nav_tip = false;
        nav_hover = -1;
        mouse = D2D1::Point2F(-1, -1);
        last_glare_mouse = mouse;
        tracking_mouse = false;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        const auto point = D2D1::Point2F(dip(GET_X_LPARAM(lparam)), dip(GET_Y_LPARAM(lparam)));
        const auto area = client_layout();
        const float width = area.width;
        caption_press = caption_at(width, point);
        if (const int option = theme_at(width, point); option >= 0) {
            caption_press = 0;
            choose_theme(window, static_cast<unsigned>(option));
            return 0;
        }
        if (palette_menu) {
            const bool within_menu = contains(theme_menu_bounds(width), point);
            const bool on_theme_btn = (caption_press == theme_button);
            palette_menu = false;
            InvalidateRect(window, nullptr, FALSE);
            if (within_menu || on_theme_btn) {
                caption_press = 0;
                return 0;
            }
        }
        if (const int item = nav_at(point); item >= 0) {
            caption_press = 0;
            switch_section(window, static_cast<NavSection>(item));
            return 0;
        }
        if (contains(logo_bounds(), point)) {
            caption_press = 0;
            switch_section(window, NavSection::Dashboard);
            return 0;
        }
        if (caption_press) {
            mouse = point;
            SetCapture(window);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (active_section == NavSection::Taskbar) {
            handle_studio_press(window, point);
            return 0;
        }
        if (active_section == NavSection::Settings) {
            handle_preferences(window, point);
            return 0;
        }
        if (showing_customization()) {
            customization_focus = -1;
            run_customization(window, customization_at(point));
            return 0;
        }
        const auto date_buttons = history_buttons(area);
        if (contains(date_buttons[0], point)) step_history(-1);
        else if (contains(date_buttons[1], point)) step_history(1);
        else if (contains(date_buttons[2], point)) choose_range(window);
        else if (contains(date_buttons[3], point)) change_range(0);
        else if (contains(area.tabs, point)) {
            const float unit = (area.tabs.right - area.tabs.left - 8) / 3;
            select_period((std::clamp)(static_cast<int>((point.x - area.tabs.left - 4) / unit), 0, 2));
        } else if (contains(search_button(area), point)) {
            toggle_search(window);
        } else if (contains(area.headings, point)) {
            int column = 0;
            for (int i = 1; i < 5 && point.x >= area.stops[i]; ++i)
                column = i;
            ascending = sort_column == column ? !ascending : column == 0;
            sort_column = column;
            first_row = 0;
            sort_rows();
            InvalidateRect(window, nullptr, FALSE);
        } else if (toggle_group_at(window, area, point) || app_limit_at(window, area, point, false)) {
            return 0;
        } else if (point.x >= area.list.right && point.x <= area.apps.right &&
                   point.y >= area.list.top && point.y < area.list.bottom) {
            const auto track = scroll_track(area);
            first_row = static_cast<int>(std::lround((point.y - track.top) / (track.bottom - track.top) *
                                          maximum_scroll(area)));
            scroll(0);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        if (active_section == NavSection::Dashboard) {
            const auto point = D2D1::Point2F(dip(GET_X_LPARAM(lparam)), dip(GET_Y_LPARAM(lparam)));
            app_limit_at(window, client_layout(), point, true);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (studio_drag != StudioDrag::None) {
            studio_drag = StudioDrag::None;
            ReleaseCapture();
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (caption_press) {
            const auto area = client_layout();
            const auto point = D2D1::Point2F(dip(GET_X_LPARAM(lparam)), dip(GET_Y_LPARAM(lparam)));
            const int clicked = caption_at(area.width, point);
            const int pressed = caption_press;
            caption_press = 0;
            ReleaseCapture();
            if (clicked == pressed) {
                if (clicked == theme_button) toggle_themes(window);
                else if (clicked == 3) DestroyWindow(window);
                else ShowWindow(window, clicked == 1 ? SW_MINIMIZE : IsZoomed(window) ? SW_RESTORE : SW_MAXIMIZE);
            }
            InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        caption_press = 0;
        studio_drag = StudioDrag::None;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        wheel_remainder -= GET_WHEEL_DELTA_WPARAM(wparam);
        if (const int steps = wheel_remainder / WHEEL_DELTA) {
            wheel_remainder %= WHEEL_DELTA;
            if (active_section == NavSection::Dashboard) {
                scroll(steps * 3);
            } else if (active_section == NavSection::Settings) {
                scroll_settings(window, static_cast<float>(steps) * 52.f);
            } else if (showing_customization()) {
                scroll_customization(window, static_cast<float>(steps) * 64.f);
            } else {
                (void)client_studio_layout();
                const float next = std::clamp(studio_scroll_y + static_cast<float>(steps) * 36.f, 0.f, studio_max_scroll);
                if (next != studio_scroll_y) {
                    studio_scroll_y = next;
                    InvalidateRect(window, nullptr, FALSE);
                }
            }
        }
        return 0;
    case WM_KEYDOWN:
        if ((GetKeyState(VK_CONTROL) & 0x8000) && wparam >= '1' && wparam <= '6' && !palette_menu) {
            switch_section(window, static_cast<NavSection>(wparam - '1'));
            return 0;
        }
        if (wparam == 'G' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_SHIFT) & 0x8000) &&
            is_liquid_glass_theme()) {
            palette_menu = false;
            toggle_desktop_glass(window);
            return 0;
        }
        if (active_section == NavSection::Dashboard && wparam == 'F' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (search_edit) SetFocus(search_edit);
            else toggle_search(window);
            return 0;
        }
        if (wparam == 'T' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            toggle_themes(window);
            return 0;
        }
        if (palette_menu) {
            switch (wparam) {
            case VK_DOWN: theme_focus = (theme_focus + 1) % theme_choices(); break;
            case VK_UP: theme_focus = (theme_focus + theme_choices() - 1) % theme_choices(); break;
            case VK_HOME: theme_focus = 0; break;
            case VK_END: theme_focus = theme_choices() - 1; break;
            case VK_RETURN:
            case VK_SPACE: choose_theme(window, theme_focus); return 0;
            case VK_ESCAPE: toggle_themes(window); return 0;
            default: return 0;
            }
            mouse = D2D1::Point2F(-1, -1);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (active_section == NavSection::Dashboard) {
            if (GetKeyState(VK_CONTROL) & 0x8000) {
                if (wparam == VK_LEFT) { step_history(-1); return 0; }
                if (wparam == VK_RIGHT) { step_history(1); return 0; }
                if (wparam == 'D') { choose_range(window); return 0; }
                if (wparam == VK_HOME) { change_range(0); return 0; }
            }
            switch (wparam) {
            case VK_LEFT: select_period((std::max)(0, period - 1)); return 0;
            case VK_RIGHT: select_period((std::min)(2, period + 1)); return 0;
            case VK_UP: scroll(-1); return 0;
            case VK_DOWN: scroll(1); return 0;
            case VK_PRIOR: scroll(-static_cast<int>(client_layout().row_count)); return 0;
            case VK_NEXT: scroll(static_cast<int>(client_layout().row_count)); return 0;
            case VK_HOME: first_row = 0; scroll(0); return 0;
            case VK_END: first_row = maximum_scroll(client_layout()); scroll(0); return 0;
            case VK_ESCAPE: if (search_edit) toggle_search(window); else DestroyWindow(window); return 0;
            }
        } else if (active_section == NavSection::Settings) {
            switch (wparam) {
            case VK_TAB:
                if (!settings_buttons.empty()) {
                    const auto count = static_cast<int>(settings_buttons.size());
                    const bool backward = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    settings_focus = settings_focus < 0 ? (backward ? count - 1 : 0) :
                        (settings_focus + (backward ? count - 1 : 1)) % count;
                    while (!settings_buttons[settings_focus].enabled)
                        settings_focus = (settings_focus + (backward ? count - 1 : 1)) % count;
                    const auto box = settings_buttons[settings_focus].box;
                    if (box.top < settings_viewport.top)
                        scroll_settings(window, box.top - settings_viewport.top - 6.f);
                    else if (box.bottom > settings_viewport.bottom)
                        scroll_settings(window, box.bottom - settings_viewport.bottom + 6.f);
                    InvalidateRect(window, nullptr, FALSE);
                }
                return 0;
            case VK_RETURN:
            case VK_SPACE:
                if (settings_focus >= 0 && settings_focus < static_cast<int>(settings_buttons.size()) &&
                    settings_buttons[settings_focus].enabled) {
                    const auto action = settings_buttons[settings_focus].action;
                    apply_preference(window, action);
                }
                return 0;
            case VK_UP: scroll_settings(window, -42.f); return 0;
            case VK_DOWN: scroll_settings(window, 42.f); return 0;
            case VK_PRIOR: scroll_settings(window, -170.f); return 0;
            case VK_NEXT: scroll_settings(window, 170.f); return 0;
            case VK_HOME: scroll_settings(window, -1000.f); return 0;
            case VK_END: scroll_settings(window, 1000.f); return 0;
            case VK_ESCAPE: switch_section(window, NavSection::Dashboard); return 0;
            }
        } else if (showing_customization()) {
            switch (wparam) {
            case VK_TAB:
                if (!customization_hits.empty()) {
                    const auto count = static_cast<int>(customization_hits.size());
                    const bool back = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    customization_focus = customization_focus < 0 ? (back ? count - 1 : 0) :
                        (customization_focus + (back ? count - 1 : 1)) % count;
                    const auto box = customization_hits[customization_focus].bounds;
                    if (box.top < customization_viewport.top) scroll_customization(window, box.top - customization_viewport.top - 6.f);
                    else if (box.bottom > customization_viewport.bottom) scroll_customization(window, box.bottom - customization_viewport.bottom + 6.f);
                    InvalidateRect(window, nullptr, FALSE);
                }
                return 0;
            case VK_RETURN:
            case VK_SPACE: run_customization(window, customization_focus); return 0;
            case VK_UP: scroll_customization(window, -40.f); return 0;
            case VK_DOWN: scroll_customization(window, 40.f); return 0;
            case VK_PRIOR: scroll_customization(window, -190.f); return 0;
            case VK_NEXT: scroll_customization(window, 190.f); return 0;
            case VK_HOME: scroll_customization(window, -customization_scroll); return 0;
            case VK_END: scroll_customization(window, customization_maximum); return 0;
            case VK_ESCAPE: switch_section(window, NavSection::Dashboard); return 0;
            }
        } else {
            (void)client_studio_layout();
            auto scroll_studio = [&](float delta) {
                const float next = std::clamp(studio_scroll_y + delta, 0.f, studio_max_scroll);
                if (next != studio_scroll_y) {
                    studio_scroll_y = next;
                    InvalidateRect(window, nullptr, FALSE);
                }
            };
            switch (wparam) {
            case VK_UP: scroll_studio(-36.f); return 0;
            case VK_DOWN: scroll_studio(36.f); return 0;
            case VK_PRIOR: scroll_studio(-160.f); return 0;
            case VK_NEXT: scroll_studio(160.f); return 0;
            case VK_HOME: if (studio_scroll_y != 0.f) { studio_scroll_y = 0.f; InvalidateRect(window, nullptr, FALSE); } return 0;
            case VK_END: if (studio_scroll_y != studio_max_scroll) { studio_scroll_y = studio_max_scroll; InvalidateRect(window, nullptr, FALSE); } return 0;
            case VK_ESCAPE: DestroyWindow(window); return 0;
            }
        }
        break;
    case WM_DESTROY: {
        KillTimer(window, customize_preview_timer);
        customize::close_pointer_preview();
        customization_hits.clear();
        customization_page = {};
        KillTimer(window, 1);
        KillTimer(window, glass_timer);
        KillTimer(window, nav_tip_timer);
        desktop_glass.reset();
        desktop_frame = {};
        KillTimer(window, tabs_timer);
        KillTimer(window, setup_timer);
        KillTimer(window, studio_preview_timer);
        if (quota_setup) {
            CloseHandle(quota_setup);
            quota_setup = nullptr;
        }
        discard_daily_apps_request();
        MSG pending{};
        while (PeekMessageW(&pending, window, daily_apps_ready, daily_apps_ready, PM_REMOVE))
            delete reinterpret_cast<DailyAppsSnapshot *>(pending.lParam);
        release_target();
        release_buffer();
        report_backdrop.invalidate();
        preview_wallpaper.invalidate();
        std::vector<DWORD>().swap(glass_canvas_cache);
        glass_cache_size = {};
        glass_cache_pos = {};
        glass_cache_theme = ~0u;
        glass_cache_zoomed = false;
        glass_cache_had_backdrop = false;
        std::vector<DWORD>().swap(preview_wp_pixels);
        preview_wp_w = preview_wp_h = 0;
        preview_wp_dpi = 0;
        preview_wp_mon = nullptr;
        preview_tb_w = preview_tb_h = 0;
        preview_tb_mode = -1;
        preview_tb_mon = nullptr;
        formats.clear();
        ellipsis.Reset();
        fonts.Reset();
        graphics.Reset();
        if (com_initialized) {
            CoUninitialize();
            com_initialized = false;
        }
        if (historic_view.loading)
            historic_view = {};
        history_cache.clear();
        window_drag = false;
        for (auto &view : views)
            if (view.loading) {
                view.loading = false;
                view.last_request = 0;
            }
        icon_loader.reset();
        search_edit = nullptr;
        app_query.clear();
        if (search_font) DeleteObject(search_font);
        search_font = nullptr;
        apps.clear();
        region_size = {};
        region_radius = 0;
        wheel_remainder = 0;
        rows.clear();
        first_row = period = 0;
        tab_motion = {};
        caption_press = 0;
        palette_menu = false;
        tracking_mouse = false;
        mouse = D2D1::Point2F(-1, -1);
        last_glare_mouse = mouse;
        active_section = NavSection::Dashboard;
        studio_loaded = false;
        studio_drag = StudioDrag::None;
        studio_scroll_y = 0.f;
        studio_max_scroll = 0.f;
        report = nullptr;
        return 0;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool ensure_report_window(HWND anchor)
{
    if (report)
        return true;
    if (!com_initialized)
        com_initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    if (!graphics && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, graphics.GetAddressOf())))
        return false;
    if (!fonts && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown **>(fonts.GetAddressOf()))))
        return false;
    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = window_class;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(1));
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;
    if (const auto anchor_dpi = GetDpiForWindow(anchor))
        dpi = anchor_dpi;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(anchor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const auto &work = monitor.rcWork;
    const LONG width = (std::min)(static_cast<LONG>(px(1100)), work.right - work.left);
    const LONG height = (std::min)(static_cast<LONG>(px(755)), work.bottom - work.top);
    CreateWindowExW(WS_EX_APPWINDOW, window_class, L"DexAura", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        work.left + (work.right - work.left - width) / 2, work.top + (work.bottom - work.top - height) / 2,
        width, height, nullptr, nullptr, cls.hInstance, nullptr);
    return report != nullptr;
}

void present_report_window(HWND anchor)
{
    if (!report)
        return;
    if ((!IsWindowVisible(report) || IsIconic(report)) && is_liquid_glass_theme()) {
        report_backdrop.capture_screen_behind(MonitorFromWindow(anchor ? anchor : report, MONITOR_DEFAULTTONEAREST));
        glass_cache_size = {};
    }
    if (IsIconic(report))
        ShowWindow(report, SW_RESTORE);
    else
        SetWindowPos(report, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    update_desktop_glass(report);
    SetForegroundWindow(report);
    SetFocus(report);
}
} // namespace

void daily_report_show(HWND anchor)
{
    if (!ensure_report_window(anchor))
        return;
    switch_section(report, NavSection::Dashboard);
    KillTimer(report, studio_preview_timer);
    if (search_edit) {
        place_search(client_layout());
        ShowWindow(search_edit, SW_SHOW);
    }
    refresh_network();
    refresh_activity();
    present_report_window(anchor);
}

void daily_report_show_taskbar(HWND anchor)
{
    if (!ensure_report_window(anchor))
        return;
    switch_section(report, NavSection::Taskbar);
    if (search_edit)
        ShowWindow(search_edit, SW_HIDE);
    taskbar_load_config(studio_taskbar);
    sync_hsv_from_rgb(studio_taskbar.color_rgb);
    studio_loaded = true;
    SetTimer(report, studio_preview_timer, 5000, nullptr);
    present_report_window(anchor);
    InvalidateRect(report, nullptr, FALSE);
}

void daily_report_close(void)
{
    if (report)
        DestroyWindow(report);
}

void daily_report_usage_changed(void)
{
    if (!report || !IsWindowVisible(report) || IsIconic(report) || active_section != NavSection::Dashboard)
        return;
    const auto damage = sidebar_today_damage(client_layout());
    InvalidateRect(report, &damage, FALSE);
}

void daily_report_meter_changed(void)
{
    if (report && IsWindowVisible(report))
        InvalidateRect(report, nullptr, FALSE);
    if (search_edit && IsWindowVisible(search_edit))
        InvalidateRect(search_edit, nullptr, TRUE);
}
