#define WIN32_LEAN_AND_MEAN
#define _UNICODE
#define _WIN32_WINNT 0x0A00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dwmapi.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <wchar.h>
#include "Usage.h"
#include "Settings.h"
#include "TaskbarSettings.h"
#include "TaskbarLayout.h"
#include "Activity.h"
#include "DailyReport.h"
#include "PeakSpeed.h"
#include "MeterRender.h"

enum { SAMPLE_TIMER = 1, DRAG_TIMER = 2, TRAY_MESSAGE = WM_APP + 1, SHOW_USAGE = WM_APP + 3,
       SHOW_REPORT = WM_APP + 6, SHOW_TASKBAR = WM_APP + 7,
       EXIT_COMMAND = 1, USAGE_COMMAND = 2, STARTUP_COMMAND = 3, LIMIT_COMMAND = 4,
       PIN_COMMAND = 5, GRAPH_COMMAND = 6, REPORT_COMMAND = 7, MOVE_COMMAND = 8,
       LEFT_COMMAND = 9, MANAGE_COMMAND = 10, RIGHT_COMMAND = 11, BYTES_COMMAND = 12, BITS_COMMAND = 13, GRAPH_SAMPLES = 60 };
static const WCHAR window_class[] = L"NetMeter.TaskbarOverlay";
static const WCHAR instance_mutex[] = L"Local\\NetMeter.TaskbarOverlay";

typedef struct {
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ old_bitmap;
    DWORD *pixels;
    BOOL graph;
    UINT dpi;
    int width;
    int height;
    int line_height;
    int padding;
} Surface;

static Surface surface;
static MIB_IF_TABLE2 *previous_table;
static ULONGLONG previous_time;
static WCHAR upload[32];
static WCHAR download[32];
static UINT taskbar_created;
static BOOL tray_added;
static BOOL repaint = TRUE;
static COLORREF last_text_color;
static BOOL last_floating_background;
static BOOL tracking_hover, metering_drag, has_moved;
static POINT drag_cursor, drag_origin, moved_to;
static unsigned applied_theme;
static unsigned applied_font_weight, applied_font_size;
static int last_left;
static int last_top;
static double rate_history[2][GRAPH_SAMPLES];
static unsigned history_next;
static unsigned history_count;

static BOOL counts_traffic(const MIB_IF_ROW2 *row)
{
    return row->InterfaceAndOperStatusFlags.HardwareInterface &&
           row->OperStatus == IfOperStatusUp &&
           row->Type != IF_TYPE_SOFTWARE_LOOPBACK && row->Type != IF_TYPE_TUNNEL;
}

static BOOL wifi_direct(const MIB_IF_ROW2 *row)
{
    const WCHAR marker[] = L"Microsoft Wi-Fi Direct Virtual Adapter";
    return row->OperStatus == IfOperStatusUp &&
           _wcsnicmp(row->Description, marker, ARRAYSIZE(marker) - 1) == 0;
}

static NET_IFINDEX hotspot_index(const MIB_IF_TABLE2 *interfaces)
{
    BOOL direct_active = FALSE;
    for (ULONG i = 0; i < interfaces->NumEntries; ++i)
        if (wifi_direct(&interfaces->Table[i])) {
            direct_active = TRUE;
            break;
        }
    if (!direct_active)
        return 0;
    MIB_UNICASTIPADDRESS_TABLE *addresses = NULL;
    if (GetUnicastIpAddressTable(AF_INET, &addresses) != NO_ERROR)
        return 0;
    NET_IFINDEX index = 0;
    for (ULONG i = 0; i < addresses->NumEntries; ++i) {
        const MIB_UNICASTIPADDRESS_ROW *address = &addresses->Table[i];
        const BYTE *octets = (const BYTE *)&address->Address.Ipv4.sin_addr;
        if (octets[0] != 192 || octets[1] != 168 || octets[2] != 137 || octets[3] != 1)
            continue;
        for (ULONG j = 0; j < interfaces->NumEntries; ++j)
            if (interfaces->Table[j].InterfaceIndex == address->InterfaceIndex && wifi_direct(&interfaces->Table[j]))
                index = address->InterfaceIndex;
    }
    FreeMibTable(addresses);
    return index;
}

static void sample_rates(HWND window)
{
    MIB_IF_TABLE2 *table = NULL;
    ULONGLONG inbound = 0;
    ULONGLONG outbound = 0, hotspot_in = 0, hotspot_out = 0;
    ULONGLONG now = GetTickCount64();
    ULONGLONG elapsed = now - previous_time;
    ULONGLONG counted_in = 0, counted_out = 0;
    WCHAR new_upload[32];
    WCHAR new_download[32];
    if (GetIfTable2(&table) != NO_ERROR) {
        lstrcpyW(new_upload, L"\u2014");
        lstrcpyW(new_download, L"\u2014");
        usage_set_hotspot(FALSE, 0, 0);
    } else {
        const NET_IFINDEX hotspot = hotspot_index(table);
        if (previous_table && elapsed && elapsed <= 3000) {
            for (ULONG index = 0; index < table->NumEntries; ++index) {
                const MIB_IF_ROW2 *row = &table->Table[index];
                const BOOL is_hotspot = hotspot && row->InterfaceIndex == hotspot;
                if (!is_hotspot && !counts_traffic(row))
                    continue;
                for (ULONG old_index = 0; old_index < previous_table->NumEntries; ++old_index) {
                    const MIB_IF_ROW2 *old_row = &previous_table->Table[old_index];
                    if (old_row->InterfaceLuid.Value != row->InterfaceLuid.Value)
                        continue;
                    if (is_hotspot && wifi_direct(old_row)) {
                        // Phone downloads leave the laptop on the Wi-Fi Direct link.
                        if (row->OutOctets >= old_row->OutOctets)
                            hotspot_in += row->OutOctets - old_row->OutOctets;
                        if (row->InOctets >= old_row->InOctets)
                            hotspot_out += row->InOctets - old_row->InOctets;
                    } else if (counts_traffic(old_row)) {
                        if (row->InOctets >= old_row->InOctets)
                            inbound += row->InOctets - old_row->InOctets;
                        if (row->OutOctets >= old_row->OutOctets)
                            outbound += row->OutOctets - old_row->OutOctets;
                    }
                    break;
                }
            }
        }
        const double samples_per_second = elapsed ? 1000.0 / (double)elapsed : 0;
        usage_set_hotspot(hotspot != 0, (ULONGLONG)(hotspot_in * samples_per_second),
                          (ULONGLONG)(hotspot_out * samples_per_second));
        // Forwarded hotspot traffic is also visible on the upstream interface.
        counted_in = inbound > hotspot_in ? inbound : hotspot_in;
        counted_out = outbound > hotspot_out ? outbound : hotspot_out;
        double sent = counted_out * samples_per_second;
        double received = counted_in * samples_per_second;
        settings_format_speed(new_upload, ARRAYSIZE(new_upload), sent);
        settings_format_speed(new_download, ARRAYSIZE(new_download), received);
        if (previous_table && elapsed && elapsed <= 3000) {
            rate_history[0][history_next] = sent;
            rate_history[1][history_next] = received;
            record_speed_peaks(received, sent);
            history_next = (history_next + 1) % GRAPH_SAMPLES;
            if (history_count < GRAPH_SAMPLES)
                ++history_count;
        }
    }
    if (previous_table)
        FreeMibTable(previous_table);
    previous_table = table;
    previous_time = now;
    usage_sample(window, counted_in, counted_out);

    if (lstrcmpW(upload, new_upload) || lstrcmpW(download, new_download)) {
        lstrcpyW(upload, new_upload);
        lstrcpyW(download, new_download);
        repaint = TRUE;
    }
    if (settings_graph_visible())
        repaint = TRUE;
}

static void free_surface(void)
{
    if (surface.old_bitmap)
        SelectObject(surface.dc, surface.old_bitmap);
    if (surface.bitmap)
        DeleteObject(surface.bitmap);
    if (surface.dc)
        DeleteDC(surface.dc);
    surface = (Surface){0};
    release_taskbar_meter_renderer();
}

static BOOL make_surface(UINT dpi, int width)
{
    const BOOL graph = settings_graph_visible();
    if (surface.dpi == dpi && surface.width == width) {
        if (surface.graph != graph) {
            surface.graph = graph;
            repaint = TRUE;
        }
        return TRUE;
    }
    free_surface();
    surface.graph = graph;
    surface.padding = MulDiv(5, (int)dpi, 96);
    surface.line_height = MulDiv(20, (int)dpi, 96);
    surface.width = width;
    surface.height = 2 * surface.line_height;

    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = surface.width;
    info.bmiHeader.biHeight = -surface.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = NULL;
    surface.dc = CreateCompatibleDC(NULL);
    surface.bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    surface.pixels = pixels;
    if (!surface.dc || !surface.bitmap || !surface.pixels) {
        free_surface();
        return FALSE;
    }
    surface.old_bitmap = SelectObject(surface.dc, surface.bitmap);
    surface.dpi = dpi;
    repaint = TRUE;
    return TRUE;
}

static DWORD registry_dword(const WCHAR *path, const WCHAR *name, DWORD fallback)
{
    DWORD value;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, path, name, RRF_RT_REG_DWORD, NULL,
                     &value, &size) == ERROR_SUCCESS)
        return value;
    return fallback;
}

static COLORREF text_color(BOOL floating_background)
{
    HIGHCONTRASTW contrast = {.cbSize = sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON))
        return GetSysColor(COLOR_WINDOWTEXT);
    const WCHAR *personalize = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    const BOOL system_light = registry_dword(personalize, L"SystemUsesLightTheme", 1) != 0;
    const BOOL light_background = floating_background ? !settings_theme_is_dark() :
                                  taskbar_uses_light_ink_background(system_light);
    return light_background
        ? RGB(18, 18, 18) : RGB(246, 246, 246);
}

static void draw_rates(HWND window, COLORREF color, BOOL floating_background)
{
    const BOOL light = GetRValue(color) + GetGValue(color) + GetBValue(color) < 384;
    const BOOL show_graph = settings_graph_visible();
    double up_hist[GRAPH_SAMPLES] = {0};
    double down_hist[GRAPH_SAMPLES] = {0};
    if (show_graph && history_count > 0) {
        const unsigned start = (history_next + GRAPH_SAMPLES - history_count) % GRAPH_SAMPLES;
        for (unsigned i = 0; i < history_count; ++i) {
            const unsigned idx = (start + i) % GRAPH_SAMPLES;
            up_hist[i] = rate_history[0][idx];
            down_hist[i] = rate_history[1][idx];
        }
    }
    if (!render_taskbar_meter(surface.pixels, surface.width, surface.height, surface.dpi,
                              upload, download, color, settings_meter_font_weight(),
                              settings_meter_font_size(), show_graph, up_hist, down_hist, history_count,
                              light, settings_theme() == THEME_LIQUID_GLASS, floating_background)) {
        const int count = surface.width * surface.height;
        for (int i = 0; i < count; ++i)
            surface.pixels[i] = 0x01000000u;
    }

    WCHAR status[96];
    swprintf(status, ARRAYSIZE(status), L"DexAura  \u2191 %ls  \u2193 %ls", upload, download);
    SetWindowTextW(window, status);
}

static BOOL fullscreen_on_monitor(HWND taskbar, const RECT *monitor)
{
    HWND foreground = GetForegroundWindow();
    if (!foreground || foreground == taskbar || GetAncestor(foreground, GA_ROOT) == taskbar ||
        foreground == GetShellWindow() ||
        foreground == GetDesktopWindow() || IsIconic(foreground))
        return FALSE;

    RECT bounds;
    if (FAILED(DwmGetWindowAttribute(foreground, DWMWA_EXTENDED_FRAME_BOUNDS,
                                     &bounds, sizeof(bounds))) &&
        !GetWindowRect(foreground, &bounds))
        return FALSE;
    return bounds.left <= monitor->left && bounds.top <= monitor->top &&
           bounds.right >= monitor->right && bounds.bottom >= monitor->bottom;
}

static void update_overlay(HWND window)
{
    const MeterPlacement placement = settings_meter_placement();
    const BOOL dragging = metering_drag && has_moved;
    const BOOL taskbar_placement = !dragging && (placement.mode == METER_LEFT || placement.mode == METER_RIGHT);
    POINT position = dragging ? moved_to : (POINT){placement.x, placement.y};
    const HWND taskbar = taskbar_placement ? FindWindowW(L"Shell_TrayWnd", NULL) : NULL;
    const HMONITOR monitor = taskbar_placement ? MonitorFromWindow(taskbar, MONITOR_DEFAULTTOPRIMARY) :
        MonitorFromPoint(position, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = {.cbSize = sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info) || fullscreen_on_monitor(taskbar, &info.rcMonitor)) {
        if (IsWindowVisible(window))
            ShowWindow(window, SW_HIDE);
        return;
    }

    RECT visible_bounds = {0};
    UINT dpi = taskbar_placement ? GetDpiForWindow(taskbar) : 0;
    if (taskbar_placement) {
        RECT bounds;
        if (!dpi || !IsWindowVisible(taskbar) || !GetWindowRect(taskbar, &bounds) ||
            !IntersectRect(&visible_bounds, &bounds, &info.rcMonitor) ||
            visible_bounds.bottom - visible_bounds.top < MulDiv(40, (int)dpi, 96) ||
            visible_bounds.right - visible_bounds.left < MulDiv(40, (int)dpi, 96)) {
            if (IsWindowVisible(window))
                ShowWindow(window, SW_HIDE);
            return;
        }
    } else {
        UINT dpi_y;
        if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &dpi_y)))
            dpi = GetDpiForWindow(window);
    }

    const BOOL vertical = visible_bounds.bottom - visible_bounds.top > visible_bounds.right - visible_bounds.left;
    const BOOL before_tray = placement.mode == METER_RIGHT;
    const LONG desired_width = MulDiv(132, (int)dpi, 96);
    TaskbarMeterSlot slot = {0};
    const BOOL has_slot = taskbar_placement && !vertical &&
        taskbar_meter_slot(window, taskbar, &visible_bounds, dpi, before_tray, &slot);
    const BOOL floating_background = taskbar_placement && !has_slot;
    if (!make_surface(dpi, has_slot ? slot.width : desired_width)) {
        if (IsWindowVisible(window))
            ShowWindow(window, SW_HIDE);
        return;
    }

    if (has_slot) {
        position.x = slot.left;
        position.y = visible_bounds.top + (visible_bounds.bottom - visible_bounds.top - surface.height) / 2;
    }
    if (taskbar_placement && vertical) {
        const BOOL on_left = visible_bounds.left <= info.rcMonitor.left;
        position.x = on_left ? visible_bounds.right + surface.padding :
                               visible_bounds.left - surface.width - surface.padding;
        position.y = before_tray ? visible_bounds.bottom - surface.height - surface.padding :
                                   visible_bounds.top + surface.padding;
    } else if (floating_background) {
        const BOOL on_top = visible_bounds.top == info.rcMonitor.top;
        position.x = before_tray ? visible_bounds.right - surface.width - surface.padding :
                                   visible_bounds.left + surface.padding;
        position.y = on_top ? visible_bounds.bottom + surface.padding :
                              visible_bounds.top - surface.height - surface.padding;
    }
    if (position.x < info.rcMonitor.left) position.x = info.rcMonitor.left;
    if (position.y < info.rcMonitor.top) position.y = info.rcMonitor.top;
    if (position.x + surface.width > info.rcMonitor.right) position.x = info.rcMonitor.right - surface.width;
    if (position.y + surface.height > info.rcMonitor.bottom) position.y = info.rcMonitor.bottom - surface.height;

    const COLORREF color = text_color(floating_background);
    if (repaint || color != last_text_color || floating_background != last_floating_background || position.x != last_left || position.y != last_top) {
        SIZE size = {surface.width, surface.height};
        POINT source = {0, 0};
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        draw_rates(window, color, floating_background);
        if (!UpdateLayeredWindow(window, NULL, &position, &size, surface.dc, &source,
                                 0, &blend, ULW_ALPHA))
            return;
        repaint = FALSE;
        last_text_color = color;
        last_floating_background = floating_background;
        last_left = position.x;
        last_top = position.y;
    }
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void add_tray_icon(HWND window)
{
    NOTIFYICONDATAW icon = {.cbSize = sizeof(icon), .hWnd = window, .uID = 1};
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", NULL);
    const UINT dpi = taskbar ? GetDpiForWindow(taskbar) : GetDpiForSystem();
    const int width = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    const int height = GetSystemMetricsForDpi(SM_CYSMICON, dpi);
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon.uCallbackMessage = TRAY_MESSAGE;
    HICON small = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, width, height, 0);
    icon.hIcon = small ? small : LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
    lstrcpyW(icon.szTip, L"DexAura");
    tray_added = Shell_NotifyIconW(NIM_ADD, &icon);
    if (small)
        DestroyIcon(small);
}

static void handle_command(HWND window, UINT command)
{
    switch (command) {
    case EXIT_COMMAND:
        DestroyWindow(window);
        break;
    case USAGE_COMMAND:
        usage_show(window);
        break;
    case REPORT_COMMAND:
        usage_dismiss();
        daily_report_show(window);
        break;
    case STARTUP_COMMAND:
        if (!settings_toggle_startup())
            MessageBoxW(window, L"Windows could not change the DexAura startup shortcut.",
                        L"DexAura", MB_OK | MB_ICONWARNING);
        break;
    case LIMIT_COMMAND:
        if (settings_edit_daily_limit(window, usage_current_limit()))
            usage_limit_changed();
        break;
    case PIN_COMMAND:
    case MOVE_COMMAND:
    case LEFT_COMMAND:
    case RIGHT_COMMAND: {
        const DWORD mode = command == PIN_COMMAND ? METER_PINNED :
                           command == MOVE_COMMAND ? METER_MOVABLE :
                           command == RIGHT_COMMAND ? METER_RIGHT : METER_LEFT;
        if (settings_set_meter_placement((MeterPlacement){mode, last_left, last_top}))
            update_overlay(window);
        break;
    }
    case MANAGE_COMMAND:
        usage_dismiss();
        daily_report_show_taskbar(window);
        break;
    case BYTES_COMMAND:
    case BITS_COMMAND:
        if (settings_set_speed_units(command == BITS_COMMAND ? SPEED_BITS : SPEED_BYTES)) {
            usage_theme_changed();
            daily_report_meter_changed();
            repaint = TRUE;
        }
        break;
    case GRAPH_COMMAND:
        if (settings_toggle_graph()) {
            repaint = TRUE;
            update_overlay(window);
        } else {
            MessageBoxW(window, L"Windows could not save the graph setting.",
                        L"DexAura", MB_OK | MB_ICONWARNING);
        }
        break;
    }
}

static void show_tray_menu(HWND window)
{
    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;
    AppendMenuW(menu, MF_STRING, USAGE_COMMAND, L"Show data usage");
    AppendMenuW(menu, MF_STRING, REPORT_COMMAND, L"Open dashboard");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (settings_starts_at_sign_in() ? MF_CHECKED : MF_UNCHECKED),
                STARTUP_COMMAND, L"Enable at boot");
    AppendMenuW(menu, MF_STRING, LIMIT_COMMAND, L"Set daily data limit\u2026");
    const MeterPlacement placement = settings_meter_placement();
    AppendMenuW(menu, MF_STRING | (placement.mode == METER_LEFT ? MF_CHECKED : MF_UNCHECKED),
                LEFT_COMMAND, L"Pin to left of taskbar");
    AppendMenuW(menu, MF_STRING | (placement.mode == METER_RIGHT ? MF_CHECKED : MF_UNCHECKED),
                RIGHT_COMMAND, L"Pin before tray (right)");
    AppendMenuW(menu, MF_STRING | (placement.mode == METER_MOVABLE ? MF_CHECKED : MF_UNCHECKED),
                MOVE_COMMAND, L"Unlock meter position");
    if (placement.mode == METER_MOVABLE || placement.mode == METER_PINNED)
        AppendMenuW(menu, MF_STRING | (placement.mode == METER_PINNED ? MF_CHECKED : MF_UNCHECKED),
                    PIN_COMMAND, L"Pin here");
    HMENU speed = CreatePopupMenu();
    if (speed) {
        AppendMenuW(speed, MF_STRING, BYTES_COMMAND, L"Bytes per second (MB/s)");
        AppendMenuW(speed, MF_STRING, BITS_COMMAND, L"Bits per second (Mb/s)");
        CheckMenuRadioItem(speed, BYTES_COMMAND, BITS_COMMAND,
                           settings_speed_units() == SPEED_BITS ? BITS_COMMAND : BYTES_COMMAND, MF_BYCOMMAND);
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)speed, L"Speed units");
    }
    AppendMenuW(menu, MF_STRING, MANAGE_COMMAND, L"Taskbar management");
    AppendMenuW(menu, MF_STRING | (settings_graph_visible() ? MF_CHECKED : MF_UNCHECKED),
                GRAPH_COMMAND, L"Show graph");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, EXIT_COMMAND, L"Exit DexAura");
    POINT cursor;
    GetCursorPos(&cursor);
    SetForegroundWindow(window);
    UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                  cursor.x, cursor.y, 0, window, NULL);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    handle_command(window, command);
}

static void finish_drag(HWND window)
{
    metering_drag = FALSE;
    KillTimer(window, DRAG_TIMER);
    if (has_moved)
        settings_set_meter_placement((MeterPlacement){METER_MOVABLE, last_left, last_top});
    else
        usage_show(window);
    has_moved = FALSE;
}

static void track_drag(HWND window)
{
    if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
        finish_drag(window);
        return;
    }
    POINT cursor;
    GetCursorPos(&cursor);
    const LONG dx = cursor.x - drag_cursor.x, dy = cursor.y - drag_cursor.y;
    if (has_moved || dx > 3 || dx < -3 || dy > 3 || dy < -3) {
        has_moved = TRUE;
        moved_to = (POINT){drag_origin.x + dx, drag_origin.y + dy};
        update_overlay(window);
    }
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (taskbar_created && message == taskbar_created) {
        taskbar_update(TRUE);
        taskbar_meter_layout_changed();
        tray_added = FALSE;
        update_overlay(window);
        return 0;
    }
    switch (message) {
    case WM_CREATE:
        if (!SetTimer(window, SAMPLE_TIMER, 1000, NULL))
            return -1;
        activity_start(window);
        return 0;
    case WM_TIMER:
        if (wparam == SAMPLE_TIMER) {
            activity_tick();
            taskbar_update(FALSE);
            sample_rates(window);
            const unsigned theme = settings_theme();
            const unsigned weight = settings_meter_font_weight();
            if (theme != applied_theme) {
                applied_theme = theme;
                usage_theme_changed();
                daily_report_meter_changed();
                repaint = TRUE;
            }
            const unsigned font_size = settings_meter_font_size();
            if (weight != applied_font_weight || font_size != applied_font_size) {
                applied_font_weight = weight;
                applied_font_size = font_size;
                repaint = TRUE;
            }
            if (!tray_added)
                add_tray_icon(window);
            update_overlay(window);
        } else if (wparam == DRAG_TIMER && metering_drag) {
            track_drag(window);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (!tracking_hover && !metering_drag) {
            TRACKMOUSEEVENT track = {sizeof(track), TME_HOVER | TME_LEAVE, window, 120};
            tracking_hover = TrackMouseEvent(&track);
        }
        return 0;
    case WM_MOUSEHOVER:
        if (!metering_drag)
            usage_hover(window);
        return 0;
    case WM_MOUSELEAVE:
        tracking_hover = FALSE;
        return 0;
    case WM_POWERBROADCAST:
        activity_power(wparam, lparam);
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        activity_session(wparam);
        return 0;
    case WM_ENDSESSION:
        if (wparam) {
            activity_save();
            usage_persist_today();
            save_speed_peaks();
        }
        return 0;
    case NETMETER_TASKBAR_LAYOUT_READY:
        update_overlay(window);
        return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        taskbar_meter_layout_changed();
        if (message != WM_SETTINGCHANGE)
            taskbar_material_environment_changed();
        applied_theme = settings_theme();
        applied_font_weight = settings_meter_font_weight();
        usage_theme_changed();
        daily_report_meter_changed();
        repaint = TRUE;
        update_overlay(window);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
        if (settings_meter_placement().mode == METER_MOVABLE) {
            usage_dismiss();
            metering_drag = TRUE;
            has_moved = FALSE;
            drag_origin = (POINT){last_left, last_top};
            GetCursorPos(&drag_cursor);
            SetTimer(window, DRAG_TIMER, 16, NULL);
        }
        return 0;
    case WM_LBUTTONUP:
        if (metering_drag)
            finish_drag(window);
        else
            usage_show(window);
        return 0;
    case WM_RBUTTONUP:
        usage_dismiss();
        show_tray_menu(window);
        return 0;
    case WM_COMMAND:
        if (!lparam)
            handle_command(window, LOWORD(wparam));
        return 0;
    case TRAY_MESSAGE:
        if (lparam == WM_RBUTTONUP)
            show_tray_menu(window);
        else if (lparam == WM_LBUTTONUP)
            handle_command(window, REPORT_COMMAND);
        return 0;
    case SHOW_USAGE:
        usage_show(window);
        return 0;
    case NETMETER_USAGE_READY:
        usage_accept(lparam);
        return 0;
    case SHOW_REPORT:
        handle_command(window, REPORT_COMMAND);
        return 0;
    case SHOW_TASKBAR:
        handle_command(window, MANAGE_COMMAND);
        return 0;
    case WM_DESTROY: {
        stop_taskbar_meter_layout();
        taskbar_stop();
        save_speed_peaks();
        KillTimer(window, SAMPLE_TIMER);
        daily_report_close();
        usage_close(window);
        activity_stop();
        NOTIFYICONDATAW icon = {.cbSize = sizeof(icon), .hWnd = window, .uID = 1};
        if (tray_added)
            Shell_NotifyIconW(NIM_DELETE, &icon);
        if (previous_table)
            FreeMibTable(previous_table);
        free_surface();
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR command, int show)
{
    (void)previous;
    (void)show;
    while (*command == L' ' || *command == L'\t')
        ++command;
    const BOOL show_usage = wcsstr(command, L"--show-usage") != NULL;
    const BOOL show_report = wcsstr(command, L"--report") != NULL;
    const BOOL show_taskbar = wcsstr(command, L"--taskbar") != NULL;
    if (wcsstr(command, L"--quit") != NULL) {
        HWND window = FindWindowW(window_class, NULL);
        if (window)
            PostMessageW(window, WM_CLOSE, 0, 0);
        return 0;
    }

    HANDLE mutex = CreateMutexW(NULL, FALSE, instance_mutex);
    if (!mutex)
        return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (show_usage || show_report || show_taskbar) {
            HWND window = FindWindowW(window_class, NULL);
            if (window) {
                DWORD owner = 0;
                if (GetWindowThreadProcessId(window, &owner))
                    AllowSetForegroundWindow(owner);
                PostMessageW(window,
                             show_taskbar ? SHOW_TASKBAR : show_report ? SHOW_REPORT : SHOW_USAGE,
                             0, 0);
            }
        }
        CloseHandle(mutex);
        return 0;
    }

    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    settings_load();
    applied_theme = settings_theme();
    applied_font_weight = settings_meter_font_weight();
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = instance,
                     .lpszClassName = window_class};
    if (!RegisterClassW(&cls)) {
        CloseHandle(mutex);
        return 1;
    }
    HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST |
                                  WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  window_class, L"DexAura", WS_POPUP, 0, 0, 0, 0,
                                  NULL, NULL, instance, NULL);
    if (!window) {
        CloseHandle(mutex);
        return 1;
    }

    taskbar_update(TRUE);
    usage_prime(window);
    sample_rates(window);
    add_tray_icon(window);
    update_overlay(window);
    if (show_taskbar)
        daily_report_show_taskbar(window);
    else if (show_report)
        daily_report_show(window);
    else if (show_usage)
        usage_show(window);

    MSG message;
    BOOL received;
    while ((received = GetMessageW(&message, NULL, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    CloseHandle(mutex);
    return received < 0 ? 1 : 0;
}
