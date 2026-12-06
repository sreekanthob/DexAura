#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include "TaskbarSettings.h"
#include "DailyReport.h"
#include "ModernTaskbar.h"
#include "TaskbarGlass.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <dwmapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <vector>

namespace {
constexpr wchar_t settings_key[] = L"Software\\NetMeter";
constexpr wchar_t settings_value[] = L"NativeTaskbarV1";
constexpr wchar_t advanced_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
constexpr wchar_t search_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Search";

struct Setting { const wchar_t *key; const wchar_t *name; DWORD fallback; };
constexpr Setting behavior_settings[]{
    {advanced_key, L"TaskbarAl", 1},
    {search_key, L"SearchboxTaskbarMode", 1},
    {advanced_key, L"ShowTaskViewButton", 1},
    {advanced_key, L"TaskbarDa", 0},
    {advanced_key, L"ShowDesktopButton", 0},
    {nullptr, nullptr, 0} // Auto-hide is an appbar setting.
};
constexpr size_t behavior_count = ARRAYSIZE(behavior_settings);
constexpr size_t widgets_index = 3;
constexpr size_t auto_hide_index = behavior_count - 1;
constexpr size_t scope_count = TB_SCOPE_SEARCH;
struct Appearance { DWORD mode = TB_MODE_NORMAL, rgb = 0x101624, alpha = 0x55; };
struct SettingChange { DWORD active = 0, existed = 0, original = 0, applied = 0; };
struct SavedSettings {
    DWORD version = 1;
    DWORD scopes = 0;
    std::array<Appearance, scope_count> appearance{};
    std::array<SettingChange, behavior_count> behaviors{};
    DWORD line_enabled = 0, line_rgb = 0x6daaff;
};

SavedSettings settings;
bool loaded;
bool conflict;
ULONGLONG last_conflict_check;
HWND last_foreground;
int foreground_menu_scope;
using SetComposition = BOOL (WINAPI *)(HWND, void *);
struct AccentPolicy { DWORD mode, flags, color, animation; };
struct CompositionData { DWORD attribute; void *data; SIZE_T size; };
struct AppliedStyle { HWND window; DWORD pid; Appearance appearance; };
std::vector<AppliedStyle> applied_styles;
Appearance primary_appearance;
bool primary_uses_xaml;
constexpr ULONGLONG material_retry_delays[]{1000, 3000, 7500, 14000};
size_t material_retry = ARRAYSIZE(material_retry_delays);
ULONGLONG material_retry_since;
struct AccentLine { HWND bar, window; RECT area{}; };
std::vector<AccentLine> accent_lines;

SetComposition composition()
{
    static const auto set = [] {
        SetComposition fn = nullptr;
        auto raw = GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute");
        static_assert(sizeof(fn) == sizeof(raw));
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
    }();
    return set;
}

HWND primary_taskbar()
{
    return FindWindowW(L"Shell_TrayWnd", nullptr);
}

DWORD windows_build()
{
    static const auto build = [] {
        wchar_t number[16]{};
        DWORD size = sizeof(number);
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                     L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, number, &size);
        return wcstoul(number, nullptr, 10);
    }();
    return build;
}

bool read_behavior(size_t index, DWORD &value)
{
    if (index == auto_hide_index) {
        APPBARDATA state{};
        state.cbSize = sizeof(state);
        state.hWnd = primary_taskbar();
        value = state.hWnd && (SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) ? 1 : 0;
        return state.hWnd != nullptr;
    }
    const auto &setting = behavior_settings[index];
    DWORD size = sizeof(value);
    value = setting.fallback;
    return RegGetValueW(HKEY_CURRENT_USER, setting.key, setting.name, RRF_RT_REG_DWORD,
                        nullptr, &value, &size) == ERROR_SUCCESS;
}

bool write_behavior(size_t index, DWORD value, bool exists = true)
{
    if (index != auto_hide_index) {
        const auto &setting = behavior_settings[index];
        if (exists)
            return RegSetKeyValueW(HKEY_CURRENT_USER, setting.key, setting.name, REG_DWORD,
                                   &value, sizeof(value)) == ERROR_SUCCESS;
        const auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, setting.key, setting.name);
        return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
    }
    APPBARDATA state{};
    state.cbSize = sizeof(state);
    state.hWnd = primary_taskbar();
    if (!state.hWnd)
        return false;
    const auto flags = SHAppBarMessage(ABM_GETSTATE, &state);
    state.lParam = static_cast<LPARAM>((flags & ABS_ALWAYSONTOP) | (value ? ABS_AUTOHIDE : 0u));
    SHAppBarMessage(ABM_SETSTATE, &state);
    DWORD actual = 0;
    return read_behavior(index, actual) && actual == value;
}

void notify_shell()
{
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"TraySettings"));
}

void load_settings()
{
    if (loaded)
        return;
    loaded = true;
    DWORD size = sizeof(settings);
    SavedSettings previous;
    if (RegGetValueW(HKEY_CURRENT_USER, settings_key, settings_value, RRF_RT_REG_BINARY, nullptr,
                     &previous, &size) == ERROR_SUCCESS && previous.version == 1 &&
        (size == sizeof(previous) || size == offsetof(SavedSettings, line_enabled)))
        settings = previous;
}

bool save_settings(const SavedSettings &next)
{
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_key, settings_value, REG_BINARY,
                        &next, sizeof(next)) != ERROR_SUCCESS)
        return false;
    settings = next;
    return true;
}

bool multiple_taskbar_tools()
{
    HANDLE processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (processes == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD session{};
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    bool found = false;
    if (Process32FirstW(processes, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"TranslucentTB.exe") &&
                _wcsicmp(entry.szExeFile, L"TaskbarX.exe") &&
                _wcsicmp(entry.szExeFile, L"RoundedTB.exe"))
                continue;
            DWORD other_session{};
            found = ProcessIdToSessionId(entry.th32ProcessID, &other_session) && session == other_session;
        } while (!found && Process32NextW(processes, &entry));
    }
    CloseHandle(processes);
    return found;
}

HWND xaml_taskbar_source(HWND window)
{
    return window ? FindWindowExW(window, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge",
                                 L"DesktopWindowXamlSource") : nullptr;
}

bool xaml_taskbar(HWND window)
{
    return window && (windows_build() >= 22621 || xaml_taskbar_source(window));
}

bool xaml_taskbar_ready(HWND window)
{
    static HWND previous_source;
    static ULONGLONG source_since;
    const auto source = xaml_taskbar_source(window);
    const auto now = GetTickCount64();
    if (source != previous_source) {
        previous_source = source;
        source_since = now;
    }
    // Attach to an initialized taskbar island so the helper registers its background control.
    return source && now - source_since >= 3000;
}

bool backend_available(HWND window)
{
    if (!window)
        return false;
    return xaml_taskbar(window) ? modern_taskbar_available() :
        windows_build() >= 10240 && composition();
}

LRESULT CALLBACK accent_line_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        const auto rgb = settings.line_rgb;
        SetDCBrushColor(dc, RGB(rgb >> 16, rgb >> 8, rgb));
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool accent_bounds(HWND bar, RECT &bounds)
{
    auto monitor = MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info), {}, {}, 0};
    RECT frame{};
    if (!IsWindowVisible(bar) || !GetWindowRect(bar, &frame) ||
        !GetMonitorInfoW(monitor, &info) || !IntersectRect(&bounds, &frame, &info.rcMonitor))
        return false;
    const int pixel = MulDiv(2, GetDpiForWindow(bar), 96);
    if (!pixel || (std::min)(bounds.right - bounds.left, bounds.bottom - bounds.top) < pixel * 6)
        return false;
    const auto foreground = GetForegroundWindow();
    RECT covering{};
    if (foreground && foreground != bar && MonitorFromWindow(foreground, MONITOR_DEFAULTTONULL) == monitor &&
        GetWindowRect(foreground, &covering) && covering.left <= info.rcMonitor.left &&
        covering.right >= info.rcMonitor.right && covering.top <= info.rcMonitor.top &&
        covering.bottom >= info.rcMonitor.bottom)
        return false;
    if (frame.right - frame.left >= frame.bottom - frame.top) {
        if (frame.top <= info.rcMonitor.top)
            bounds.top = bounds.bottom - pixel;
        else
            bounds.bottom = bounds.top + pixel;
    } else if (frame.left <= info.rcMonitor.left) {
        bounds.left = bounds.right - pixel;
    } else {
        bounds.right = bounds.left + pixel;
    }
    return true;
}

void remove_accent_lines()
{
    for (const auto &line : accent_lines)
        DestroyWindow(line.window);
    accent_lines.clear();
}

bool update_accent_lines(bool repaint)
{
    if (!settings.line_enabled) {
        remove_accent_lines();
        return true;
    }
    using BarList = std::vector<HWND>;
    BarList bars;
    if (const auto primary = primary_taskbar())
        bars.push_back(primary);
    for (HWND bar = nullptr; (bar = FindWindowExW(nullptr, bar, L"Shell_SecondaryTrayWnd", nullptr));)
        bars.push_back(bar);
    accent_lines.erase(std::remove_if(accent_lines.begin(), accent_lines.end(), [&](const auto &line) {
        if (std::find(bars.begin(), bars.end(), line.bar) != bars.end())
            return false;
        DestroyWindow(line.window);
        return true;
    }), accent_lines.end());
    const auto instance = GetModuleHandleW(nullptr);
    constexpr wchar_t name[] = L"NetMeter.TaskbarAccent";
    static const bool registered = [instance] {
        WNDCLASSW window{};
        window.hInstance = instance;
        window.lpfnWndProc = accent_line_proc;
        window.lpszClassName = L"NetMeter.TaskbarAccent";
        return RegisterClassW(&window) != 0;
    }();
    if (!registered)
        return false;
    bool success = true;
    for (const auto bar : bars) {
        auto line = std::find_if(accent_lines.begin(), accent_lines.end(), [&](const auto &entry) {
            return entry.bar == bar;
        });
        RECT area{};
        if (!accent_bounds(bar, area)) {
            if (line != accent_lines.end() && IsWindowVisible(line->window))
                ShowWindow(line->window, SW_HIDE);
            continue;
        }
        if (line == accent_lines.end()) {
            const auto window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                name, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
            if (!window || !SetLayeredWindowAttributes(window, 0, 210, LWA_ALPHA)) {
                if (window)
                    DestroyWindow(window);
                success = false;
                continue;
            }
            accent_lines.push_back({bar, window});
            line = accent_lines.end() - 1;
        }
        if (!EqualRect(&area, &line->area) || !IsWindowVisible(line->window)) {
            if (SetWindowPos(line->window, HWND_TOPMOST, area.left, area.top, area.right - area.left,
                             area.bottom - area.top, SWP_NOACTIVATE | SWP_SHOWWINDOW))
                line->area = area;
            else
                success = false;
        }
        if (repaint)
            InvalidateRect(line->window, nullptr, FALSE);
    }
    return success;
}

bool same_style(const Appearance &a, const Appearance &b)
{
    return a.mode == b.mode && a.rgb == b.rgb && a.alpha == b.alpha;
}

bool write_appearance(HWND window, const Appearance &look)
{
    if (look.mode == TB_MODE_NORMAL)
        return PostMessageW(window, WM_DWMCOMPOSITIONCHANGED, 0, 0) != FALSE;
    const auto set = composition();
    if (!set)
        return false;
    const DWORD red = (look.rgb >> 16) & 255u, green = (look.rgb >> 8) & 255u, blue = look.rgb & 255u;
    DWORD alpha = look.alpha & 255u;
    AccentPolicy policy{};
    switch (look.mode) {
    case TB_MODE_CLEAR: policy.mode = 2; break;
    case TB_MODE_LIQUID_GLASS:
    case TB_MODE_BLUR: policy.mode = 3; break;
    case TB_MODE_ACRYLIC: policy.mode = 4; alpha = (std::max)(1ul, alpha); break;
    case TB_MODE_OPAQUE: policy.mode = 1; alpha = 255; break;
    default: return false;
    }
    policy.flags = look.mode == TB_MODE_ACRYLIC ? 0 : 2;
    policy.color = (alpha << 24) | (blue << 16) | (green << 8) | red;
    CompositionData data{19, &policy, sizeof(policy)};
    return set(window, &data) != FALSE;
}

void clear_appearance(bool restore)
{
    primary_appearance = {};
    stop_taskbar_glass();
    for (const auto &style : applied_styles) {
        DWORD pid{};
        GetWindowThreadProcessId(style.window, &pid);
        if (restore && pid == style.pid && style.appearance.mode != TB_MODE_NORMAL)
            write_appearance(style.window, {});
    }
    applied_styles.clear();
}

int menu_scope()
{
    const auto foreground = GetForegroundWindow();
    if (foreground == last_foreground)
        return foreground_menu_scope;
    last_foreground = foreground;
    foreground_menu_scope = 0;
    DWORD pid{};
    GetWindowThreadProcessId(foreground, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return 0;
    wchar_t path[MAX_PATH]{};
    DWORD length = ARRAYSIZE(path);
    if (QueryFullProcessImageNameW(process, 0, path, &length)) {
        const auto *name = wcsrchr(path, L'\\');
        if (name) {
            if (!_wcsicmp(name + 1, L"StartMenuExperienceHost.exe"))
                foreground_menu_scope = TB_SCOPE_START;
            else if (!_wcsicmp(name + 1, L"SearchHost.exe") || !_wcsicmp(name + 1, L"SearchApp.exe"))
                foreground_menu_scope = TB_SCOPE_SEARCH;
        }
    }
    CloseHandle(process);
    return foreground_menu_scope;
}

struct WindowState { HMONITOR monitor; int scope = TB_SCOPE_DESKTOP; };
BOOL CALLBACK window_state(HWND window, LPARAM argument)
{
    auto &state = *reinterpret_cast<WindowState *>(argument);
    if (!IsWindowVisible(window) || IsIconic(window) || GetWindow(window, GW_OWNER) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return TRUE;
    wchar_t kind[48]{};
    GetClassNameW(window, kind, ARRAYSIZE(kind));
    if (!wcscmp(kind, L"Shell_TrayWnd") || !wcscmp(kind, L"Shell_SecondaryTrayWnd") ||
        !wcscmp(kind, L"Progman") || !wcscmp(kind, L"WorkerW") ||
        !wcscmp(kind, L"Windows.UI.Core.CoreWindow"))
        return TRUE;
    DWORD cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    if (MonitorFromWindow(window, MONITOR_DEFAULTTONULL) != state.monitor)
        return TRUE;
    if (IsZoomed(window)) {
        state.scope = TB_SCOPE_MAXIMIZED;
        return FALSE;
    }
    state.scope = TB_SCOPE_VISIBLE;
    return TRUE;
}

const Appearance &configured_appearance(int scope)
{
    const auto flag = 1u << (scope - 1);
    return settings.appearance[(settings.scopes & flag) ? scope - 1 : 0];
}

bool apply_appearance(bool force)
{
    const auto primary = primary_taskbar();
    if (!backend_available(primary))
        return false;
    std::vector<AppliedStyle> active;
    std::vector<TaskbarMaterial> materials;
    std::vector<TaskbarGlassMaterial> glass;
    const bool modern = xaml_taskbar(primary);
    if (modern && !xaml_taskbar_ready(primary))
        return true;
    primary_uses_xaml = modern;
    const int menu = menu_scope();
    bool success = true;
    auto apply_window = [&](HWND window) {
        if (!backend_available(window)) {
            success = false;
            return;
        }
        DWORD pid{};
        GetWindowThreadProcessId(window, &pid);
        WindowState state{MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)};
        const bool use_menu = menu && (settings.scopes & (1u << (menu - 1))) &&
            MonitorFromWindow(last_foreground, MONITOR_DEFAULTTONEAREST) == state.monitor;
        if (!use_menu && (settings.scopes & 6u))
            EnumWindows(window_state, reinterpret_cast<LPARAM>(&state));
        const auto &look = configured_appearance(use_menu ? menu : state.scope);
        if (look.mode == TB_MODE_LIQUID_GLASS)
            glass.push_back({window, look.rgb, look.alpha});
        if (modern) {
            if (window == primary)
                primary_appearance = look;
            materials.push_back({window, static_cast<int>(look.mode), look.rgb, look.alpha});
            return;
        }
        const auto current = std::find_if(applied_styles.begin(), applied_styles.end(), [&](const auto &entry) {
            return entry.window == window && entry.pid == pid;
        });
        if (look.mode == TB_MODE_NORMAL && current == applied_styles.end()) {
            if (window == primary)
                primary_appearance = look;
            return;
        }
        if (force || current == applied_styles.end() || !same_style(current->appearance, look)) {
            if (!write_appearance(window, look)) {
                success = false;
                if (current != applied_styles.end())
                    active.push_back(*current);
                return;
            }
        }
        if (window == primary)
            primary_appearance = look;
        active.push_back({window, pid, look});
    };
    apply_window(primary);
    for (HWND bar = nullptr; (bar = FindWindowExW(nullptr, bar, L"Shell_SecondaryTrayWnd", nullptr));)
        apply_window(bar);
    applied_styles.swap(active);
    if (!modern || !success) {
        set_taskbar_glass(success ? std::move(glass) : std::vector<TaskbarGlassMaterial>{});
        return success;
    }
    if (modern_taskbar_state() == ModernTaskbarState::idle &&
        std::none_of(materials.begin(), materials.end(), [](const auto &item) { return item.mode != TB_MODE_NORMAL; }))
        return true;
    const bool queued = modern_taskbar_show(primary, std::move(materials), force);
    const auto state = modern_taskbar_state();
    set_taskbar_glass(queued && state != ModernTaskbarState::failed ?
                     std::move(glass) : std::vector<TaskbarGlassMaterial>{});
    return queued;
}
} // namespace

void taskbar_material_environment_changed()
{
    load_settings();
    if (settings.scopes) {
        material_retry_since = GetTickCount64();
        material_retry = 0;
    }
}

void taskbar_update(BOOL explorer_changed)
{
    load_settings();
    static HWND previous_bar = nullptr;
    const HWND bar = primary_taskbar();
    if (explorer_changed || bar != previous_bar) {
        previous_bar = bar;
        explorer_changed = TRUE;
        clear_appearance(false);
        modern_taskbar_reset(false);
        remove_accent_lines();
        taskbar_material_environment_changed();
    }
    update_accent_lines(explorer_changed != FALSE);
    if (!settings.scopes || !taskbar_appearance_supported())
        return;
    if (taskbar_appearance_conflict()) {
        clear_appearance(false);
        modern_taskbar_reset(false);
        return;
    }
    bool force = explorer_changed != FALSE;
    const auto elapsed = GetTickCount64() - material_retry_since;
    // Explorer can acknowledge a material as soon as the shell window exists.
    // Its XAML background may still be initializing or recreated after a DPI change.
    while (material_retry < ARRAYSIZE(material_retry_delays) && elapsed >= material_retry_delays[material_retry]) {
        ++material_retry;
        force = true;
    }
    apply_appearance(force);
}

void taskbar_stop()
{
    stop_taskbar_glass();
    remove_accent_lines();
    const bool restore = !taskbar_appearance_conflict();
    modern_taskbar_shutdown(restore);
    if (!applied_styles.empty())
        clear_appearance(restore);
}

BOOL taskbar_uses_light_ink_background(BOOL system_light)
{
    if (primary_appearance.mode == TB_MODE_NORMAL ||
        (primary_uses_xaml && modern_taskbar_state() != ModernTaskbarState::applied))
        return system_light;
    const auto opacity = primary_appearance.mode == TB_MODE_OPAQUE ? 255u : primary_appearance.alpha;
    const auto rgb = primary_appearance.rgb;
    const auto tint_luma = (54 * ((rgb >> 16) & 255) + 183 * ((rgb >> 8) & 255) + 19 * (rgb & 255)) / 256;
    const auto base_luma = system_light ? 237u : 28u;
    return (tint_luma * opacity + base_luma * (255 - opacity)) >= 117 * 255u;
}

bool taskbar_appearance_supported()
{
    return backend_available(primary_taskbar());
}

bool taskbar_appearance_conflict()
{
    const auto now = GetTickCount64();
    if (!last_conflict_check || now - last_conflict_check >= 3000) {
        last_conflict_check = now;
        conflict = multiple_taskbar_tools();
    }
    return conflict;
}

bool taskbar_load_config(TaskbarConfig &config)
{
    load_settings();
    const auto look = configured_appearance(config.scope == TB_SCOPE_ALL ? TB_SCOPE_DESKTOP : config.scope);
    config.mode = static_cast<int>(look.mode);
    config.color_rgb = look.rgb;
    config.alpha = look.alpha;
    config.show_line = settings.line_enabled != 0;
    if (!settings.scopes && config.show_line)
        config.color_rgb = settings.line_rgb;
    DWORD values[behavior_count]{};
    for (size_t i = 0; i < behavior_count; ++i)
        read_behavior(i, values[i]);
    config.alignment = values[0] != 0;
    config.search_mode = static_cast<int>((std::min)(3ul, values[1]));
    config.show_task_view = values[2] != 0;
    config.show_widgets = values[3] != 0;
    config.show_peek = values[4] != 0;
    config.auto_hide = values[5] != 0;
    return true;
}

TaskbarApply taskbar_apply_config(const TaskbarConfig &config, bool &widgets_in_settings)
{
    load_settings();
    widgets_in_settings = false;
    const std::array<DWORD, behavior_count> desired{static_cast<DWORD>(config.alignment),
        static_cast<DWORD>(config.search_mode), config.show_task_view, config.show_widgets, config.show_peek,
        config.auto_hide};
    bool ok = true, changed = false;
    for (size_t i = 0; i < behavior_count; ++i) {
        if (windows_build() < 22000 && (i == 0 || i == widgets_index || i == 4))
            continue;
        DWORD current{};
        const bool exists = read_behavior(i, current);
        if (current == desired[i])
            continue;
        auto next = settings;
        auto &record = next.behaviors[i];
        if (!record.active || !exists || current != record.applied)
            record = {1, exists, current, desired[i]};
        else
            record.applied = desired[i];
        const auto previous = settings;
        if (!save_settings(next)) {
            ok = false;
        } else if (!write_behavior(i, desired[i])) {
            const bool rolled_back = save_settings(previous);
            widgets_in_settings = i == widgets_index && rolled_back;
            if (!widgets_in_settings)
                ok = false;
        } else {
            changed = true;
        }
    }
    if (changed)
        notify_shell();
    if (!ok)
        return TaskbarApply::failed;
    if (settings.line_enabled != static_cast<DWORD>(config.show_line) ||
        (config.show_line && settings.line_rgb != config.color_rgb)) {
        const auto previous = settings;
        auto next = settings;
        next.line_enabled = config.show_line;
        next.line_rgb = config.color_rgb;
        if (!save_settings(next))
            return TaskbarApply::failed;
        if (!update_accent_lines(true)) {
            save_settings(previous);
            update_accent_lines(true);
            return TaskbarApply::failed;
        }
    }
    if (config.mode == TB_MODE_NORMAL && !settings.scopes)
        return TaskbarApply::applied;
    if (!taskbar_appearance_supported())
        return TaskbarApply::appearance_unavailable;
    if (taskbar_appearance_conflict())
        return TaskbarApply::appearance_conflict;
    auto next = settings;
    const DWORD mask = config.scope == TB_SCOPE_ALL ? 7u : 1u << (config.scope - 1);
    next.scopes |= mask;
    const Appearance look{static_cast<DWORD>(config.mode), config.color_rgb, config.alpha};
    for (size_t i = 0; i < next.appearance.size(); ++i)
        if (mask & (1u << i))
            next.appearance[i] = look;
    const auto previous = settings;
    if (!save_settings(next))
        return TaskbarApply::failed;
    if (!apply_appearance(true)) {
        save_settings(previous);
        clear_appearance(true);
        taskbar_update(FALSE);
        return TaskbarApply::failed;
    }
    const auto primary = primary_taskbar();
    return xaml_taskbar(primary) && (!xaml_taskbar_ready(primary) ||
        modern_taskbar_state() == ModernTaskbarState::pending) ?
        TaskbarApply::appearance_pending : TaskbarApply::applied;
}

bool taskbar_restore_settings(TaskbarConfig &config)
{
    load_settings();
    auto next = settings;
    next.scopes = 0;
    next.line_enabled = 0;
    next.appearance = {};
    if (!save_settings(next))
        return false;
    remove_accent_lines();
    const bool restore = !taskbar_appearance_conflict();
    modern_taskbar_reset(restore);
    clear_appearance(restore);
    bool changed = false, ok = true;
    for (size_t i = 0; i < behavior_count; ++i) {
        const auto &record = settings.behaviors[i];
        if (!record.active)
            continue;
        DWORD current{};
        const bool exists = read_behavior(i, current);
        if (i == auto_hide_index && !exists) {
            ok = false;
            continue;
        }
        if (exists && current == record.applied) {
            if (!write_behavior(i, record.original, record.existed != 0)) {
                ok = false;
                continue;
            }
            changed = true;
        }
        next.behaviors[i] = {};
    }
    if (changed)
        notify_shell();
    config = {};
    taskbar_load_config(config);
    return save_settings(next) && ok;
}

void settings_open_taskbar_manager(HWND owner)
{
    daily_report_show_taskbar(owner);
}
