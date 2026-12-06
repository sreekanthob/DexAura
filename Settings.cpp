#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <cmath>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <shlobj.h>
#include <propkey.h>
#include <propvarutil.h>
#include <wrl/client.h>
#include <climits>
#include <cwchar>
#include <cwctype>
#include <string>
#include "Settings.h"
#include "SettingsResources.h"
#include "Theme.h"
#include "AppQuota.h"
#include "Usage.h"
#include "UsageData.h"

namespace {
using Microsoft::WRL::ComPtr;
constexpr wchar_t settings_path[] = L"Software\\NetMeter";
constexpr wchar_t startup_approval[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
constexpr wchar_t shortcut_name[] = L"DexAura.lnk";
constexpr wchar_t legacy_shortcut_name[] = L"NetMeter.lnk";
// Preserve the shell identity and grouping of existing taskbar pins.
constexpr wchar_t application_id[] = L"NetMeter.TaskbarMonitor";
constexpr ULONGLONG bytes_per_gb = 1000000000;
ULONGLONG daily_limit;
DWORD graph_enabled;
DWORD selected_theme;
DWORD speed_unit;
DWORD meter_font_size = METER_FONT_DEFAULT;
DWORD animations = 1;
DWORD refresh_seconds = 120;
DWORD automatic_theme;
DWORD meter_font_weight = METER_WEIGHT_REGULAR;
MeterPlacement meter_placement{};

std::wstring shortcut_path(REFKNOWNFOLDERID folder, const wchar_t *name = shortcut_name)
{
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folder, 0, nullptr, &path)))
        return {};
    std::wstring full(path);
    CoTaskMemFree(path);
    full += L'\\';
    full += name;
    return full;
}

bool shortcut_exists(const std::wstring &path)
{
    if (path.empty())
        return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool create_shortcut(const std::wstring &path, const wchar_t *arguments)
{
    if (path.empty())
        return false;
    const bool exists = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized))
        return false;
    bool success = false;
    {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        ComPtr<IPropertyStore> store;
        wchar_t exe[32768];
        DWORD length = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
        if (length && length < ARRAYSIZE(exe) &&
            SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link->SetPath(exe)) && SUCCEEDED(link->SetArguments(arguments)) &&
            SUCCEEDED(link->SetDescription(L"DexAura network monitor")) &&
            SUCCEEDED(link->SetIconLocation(exe, 0)) &&
            SUCCEEDED(link.As(&store)) && SUCCEEDED(link.As(&file))) {
            PROPVARIANT identity;
            if (SUCCEEDED(InitPropVariantFromString(application_id, &identity))) {
                success = SUCCEEDED(store->SetValue(PKEY_AppUserModel_ID, identity)) &&
                          SUCCEEDED(store->Commit()) && SUCCEEDED(file->Save(path.c_str(), TRUE));
                PropVariantClear(&identity);
            }
        }
    }
    CoUninitialize();
    if (success)
        SHChangeNotify(exists ? SHCNE_UPDATEITEM : SHCNE_CREATE, SHCNF_PATHW, path.c_str(), nullptr);
    return success;
}

bool remove_shortcut(const std::wstring &path)
{
    if (!DeleteFileW(path.c_str()))
        return false;
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, path.c_str(), nullptr);
    return true;
}

bool legacy_shortcut_exists(const std::wstring &path)
{
    if (!shortcut_exists(path) || FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return false;
    bool matches = false;
    {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        wchar_t target[32768]{};
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load(path.c_str(), STGM_READ)) &&
            SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH))) {
            const auto *leaf = wcsrchr(target, L'\\');
            matches = leaf && !_wcsicmp(leaf + 1, L"NetMeter.exe");
        }
    }
    CoUninitialize();
    return matches;
}

bool startup_approved(const wchar_t *name = shortcut_name)
{
    BYTE data[32];
    DWORD size = sizeof(data);
    return RegGetValueW(HKEY_CURRENT_USER, startup_approval, name, RRF_RT_REG_BINARY, nullptr,
                        data, &size) != ERROR_SUCCESS || !size || (data[0] != 3 && data[0] != 7);
}

bool copy_startup_approval()
{
    BYTE data[32];
    DWORD size = sizeof(data);
    const auto read = RegGetValueW(HKEY_CURRENT_USER, startup_approval, legacy_shortcut_name,
                                   RRF_RT_REG_BINARY, nullptr, data, &size);
    if (read == ERROR_FILE_NOT_FOUND) {
        const auto removed = RegDeleteKeyValueW(HKEY_CURRENT_USER, startup_approval, shortcut_name);
        return removed == ERROR_SUCCESS || removed == ERROR_FILE_NOT_FOUND;
    }
    return read == ERROR_SUCCESS && RegSetKeyValueW(HKEY_CURRENT_USER, startup_approval,
                                                   shortcut_name, REG_BINARY, data, size) == ERROR_SUCCESS;
}

void migrate_shortcut(REFKNOWNFOLDERID folder, const wchar_t *arguments, bool startup)
{
    const auto path = shortcut_path(folder);
    const auto legacy = shortcut_path(folder, legacy_shortcut_name);
    if (path.empty() || shortcut_exists(path) || !legacy_shortcut_exists(legacy) ||
        (startup && !copy_startup_approval()))
        return;
    if (create_shortcut(path, arguments) && !remove_shortcut(legacy))
        remove_shortcut(path);
}

std::wstring editable_limit(ULONGLONG bytes)
{
    wchar_t value[48];
    swprintf(value, ARRAYSIZE(value), L"%llu.%09llu", bytes / bytes_per_gb, bytes % bytes_per_gb);
    std::wstring result(value);
    while (result.back() == L'0')
        result.pop_back();
    if (result.back() == L'.')
        result.pop_back();
    return result;
}

ULONGLONG parse_limit(const wchar_t *text)
{
    while (iswspace(*text))
        ++text;
    ULONGLONG whole = 0, fraction = 0, precision = bytes_per_gb;
    bool had_digits = false;
    while (*text >= L'0' && *text <= L'9') {
        if (whole > ULLONG_MAX / (10 * bytes_per_gb))
            return 0;
        whole = whole * 10 + (*text++ - L'0');
        had_digits = true;
    }
    if (*text == L'.') {
        ++text;
        while (*text >= L'0' && *text <= L'9') {
            precision /= 10;
            fraction += precision * (*text++ - L'0');
            had_digits = true;
        }
    }
    while (iswspace(*text))
        ++text;
    if (!had_digits || *text || whole > (ULLONG_MAX - fraction) / bytes_per_gb)
        return 0;
    return whole * bytes_per_gb + fraction;
}

INT_PTR CALLBACK daily_dialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (const auto colors = settings_dialog_colors(message, wparam, lparam))
        return colors;
    if (message == WM_INITDIALOG) {
        settings_style_dialog(dialog);
        const auto effective = *reinterpret_cast<const ULONGLONG *>(lparam);
        const auto value = editable_limit(daily_limit ? daily_limit : effective);
        SetDlgItemTextW(dialog, NETMETER_DAILY_VALUE, value.c_str());
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wparam) == IDOK) {
        wchar_t value[80];
        const auto edit = GetDlgItem(dialog, NETMETER_DAILY_VALUE);
        const bool too_long = GetWindowTextLengthW(edit) >= static_cast<int>(ARRAYSIZE(value));
        GetWindowTextW(edit, value, ARRAYSIZE(value));
        const auto next = too_long ? 0 : parse_limit(value);
        if (!next) {
            MessageBoxW(dialog, L"Enter a daily limit in GB greater than zero, such as 5 or 7.5.",
                        L"Daily data limit", MB_OK | MB_ICONINFORMATION);
            SetFocus(edit);
            return TRUE;
        }
        if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"DailyLimitBytes", REG_QWORD,
                            &next, sizeof(next)) != ERROR_SUCCESS) {
            MessageBoxW(dialog, L"Windows could not save your daily limit.", L"DexAura", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        daily_limit = next;
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

struct AppLimitEdit {
    const std::wstring &name;
    ULONGLONG value;
};

INT_PTR CALLBACK app_limit_dialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (const auto colors = settings_dialog_colors(message, wparam, lparam))
        return colors;
    if (message == WM_INITDIALOG) {
        settings_style_dialog(dialog);
        auto *edit = reinterpret_cast<AppLimitEdit *>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        SetDlgItemTextW(dialog, NETMETER_APP_LIMIT_LABEL, edit->name.c_str());
        if (edit->value)
            SetDlgItemTextW(dialog, NETMETER_DAILY_VALUE, editable_limit(edit->value).c_str());
        SendDlgItemMessageW(dialog, NETMETER_DAILY_VALUE, EM_SETLIMITTEXT, 22, 0);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    switch (LOWORD(wparam)) {
    case IDOK: {
        wchar_t text[32]{};
        GetDlgItemTextW(dialog, NETMETER_DAILY_VALUE, text, ARRAYSIZE(text));
        const auto value = parse_limit(text);
        if (!value) {
            MessageBoxW(dialog, L"Enter a daily limit in GB greater than zero. For example, 0.25 is 250 MB.",
                        L"App daily limit", MB_OK | MB_ICONINFORMATION);
            return TRUE;
        }
        auto *edit = reinterpret_cast<AppLimitEdit *>(GetWindowLongPtrW(dialog, DWLP_USER));
        edit->value = value;
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    default:
        return FALSE;
    }
}

}

namespace {
COLORREF dialog_rgb(unsigned color)
{
    return RGB(color >> 16, color >> 8, color);
}

BOOL CALLBACK style_dialog_control(HWND control, LPARAM dark)
{
    wchar_t kind[32]{};
    GetClassNameW(control, kind, ARRAYSIZE(kind));
    if (!_wcsicmp(kind, L"Button")) {
        const auto style = GetWindowLongPtrW(control, GWL_STYLE);
        SetWindowLongPtrW(control, GWL_STYLE, (style & ~BS_TYPEMASK) | BS_OWNERDRAW);
    } else if (dark && (!_wcsicmp(kind, L"Edit") || !_wcsicmp(kind, DATETIMEPICK_CLASSW))) {
        SetWindowTheme(control, L"DarkMode_Explorer", nullptr);
    }
    return TRUE;
}
}

void settings_style_dialog(HWND dialog)
{
    const BOOL dark = is_dark_theme();
    DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
    EnumChildWindows(dialog, style_dialog_control, dark);
    SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
}

void settings_style_calendar(HWND calendar)
{
    const auto &theme = current_theme();
    if (!calendar)
        return;
    SetWindowTheme(calendar, L"", L"");
    MonthCal_SetColor(calendar, MCSC_BACKGROUND, dialog_rgb(theme.canvas_top));
    MonthCal_SetColor(calendar, MCSC_MONTHBK, dialog_rgb(theme.surface_top));
    MonthCal_SetColor(calendar, MCSC_TEXT, dialog_rgb(theme.ink));
    MonthCal_SetColor(calendar, MCSC_TRAILINGTEXT, dialog_rgb(theme.muted));
    MonthCal_SetColor(calendar, MCSC_TITLEBK, dialog_rgb(theme.control));
    MonthCal_SetColor(calendar, MCSC_TITLETEXT, dialog_rgb(theme.ink));
}

INT_PTR settings_dialog_colors(UINT message, WPARAM wparam, LPARAM lparam)
{
    const auto &theme = current_theme();
    if (message == WM_DRAWITEM) {
        const auto &item = *reinterpret_cast<const DRAWITEMSTRUCT *>(lparam);
        if (item.CtlType != ODT_BUTTON)
            return 0;
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        const bool primary = item.CtlID == IDOK;
        const auto dc = item.hDC;
        const auto pen = GetStockObject(DC_PEN), brush = GetStockObject(DC_BRUSH);
        const int saved = SaveDC(dc);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
        SetDCPenColor(dc, dialog_rgb(primary ? theme.accent : theme.border));
        SetDCBrushColor(dc, dialog_rgb(selected || primary ? theme.control_hover : theme.control));
        const auto box = item.rcItem;
        RoundRect(dc, box.left, box.top, box.right, box.bottom, 7, 7);
        if (const auto font = SendMessageW(item.hwndItem, WM_GETFONT, 0, 0))
            SelectObject(dc, reinterpret_cast<HFONT>(font));
        SetTextColor(dc, dialog_rgb(theme.ink));
        SetBkMode(dc, TRANSPARENT);
        wchar_t name[80]{};
        GetWindowTextW(item.hwndItem, name, ARRAYSIZE(name));
        auto text = box;
        DrawTextW(dc, name, -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (item.itemState & ODS_FOCUS) {
            InflateRect(&text, -3, -3);
            DrawFocusRect(dc, &text);
        }
        RestoreDC(dc, saved);
        return TRUE;
    }
    if (message != WM_CTLCOLORDLG && message != WM_CTLCOLORSTATIC && message != WM_CTLCOLOREDIT)
        return 0;
    const auto dc = reinterpret_cast<HDC>(wparam);
    const auto bg = dialog_rgb(message == WM_CTLCOLOREDIT ? theme.control : theme.canvas_top);
    SetTextColor(dc, dialog_rgb(theme.ink));
    SetBkColor(dc, bg);
    SetDCBrushColor(dc, bg);
    return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
}

void settings_load(void)
{
    DWORD size = sizeof(graph_enabled);
    RegGetValueW(HKEY_CURRENT_USER, settings_path, L"ShowGraph", RRF_RT_REG_DWORD, nullptr, &graph_enabled, &size);
    size = sizeof(daily_limit);
    RegGetValueW(HKEY_CURRENT_USER, settings_path, L"DailyLimitBytes", RRF_RT_REG_QWORD, nullptr, &daily_limit, &size);
    size = sizeof(selected_theme);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"ThemeV3", RRF_RT_REG_DWORD, nullptr,
                     &selected_theme, &size) != ERROR_SUCCESS || selected_theme >= theme_count) {
        DWORD prior = ~DWORD{0}, legacy = ~DWORD{0};
        size = sizeof(prior);
        RegGetValueW(HKEY_CURRENT_USER, settings_path, L"ThemeV2", RRF_RT_REG_DWORD, nullptr, &prior, &size);
        size = sizeof(legacy);
        RegGetValueW(HKEY_CURRENT_USER, settings_path, L"Theme", RRF_RT_REG_DWORD, nullptr, &legacy, &size);
        const DWORD legacy_category = legacy == 16 ? THEME_LIQUID_GLASS :
                                      legacy >= 10 && legacy < 16 ? THEME_DARK : THEME_LIGHT;
        if (legacy < 16 && (prior > THEME_LIQUID_GLASS || prior == legacy_category))
            selected_theme = THEME_FIRST_VARIANT + legacy;
        else
            selected_theme = prior <= THEME_LIQUID_GLASS ? prior : legacy_category;
    }
    size = sizeof(speed_unit);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"SpeedUnit", RRF_RT_REG_DWORD, nullptr,
                     &speed_unit, &size) != ERROR_SUCCESS || speed_unit > SPEED_BITS)
        speed_unit = SPEED_BYTES;
    size = sizeof(automatic_theme);
    RegGetValueW(HKEY_CURRENT_USER, settings_path, L"AutomaticTheme", RRF_RT_REG_DWORD,
                 nullptr, &automatic_theme, &size);
    size = sizeof(meter_font_weight);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"MeterFontWeight", RRF_RT_REG_DWORD,
                     nullptr, &meter_font_weight, &size) != ERROR_SUCCESS ||
        meter_font_weight > METER_WEIGHT_SEMIBOLD)
        meter_font_weight = METER_WEIGHT_REGULAR;
    size = sizeof(meter_font_size);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"MeterFontSize", RRF_RT_REG_DWORD, nullptr,
                     &meter_font_size, &size) != ERROR_SUCCESS ||
        meter_font_size < METER_FONT_MIN || meter_font_size > METER_FONT_MAX)
        meter_font_size = METER_FONT_DEFAULT;
    size = sizeof(animations);
    RegGetValueW(HKEY_CURRENT_USER, settings_path, L"Animations", RRF_RT_REG_DWORD, nullptr, &animations, &size);
    size = sizeof(refresh_seconds);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"RefreshSeconds", RRF_RT_REG_DWORD, nullptr,
                     &refresh_seconds, &size) != ERROR_SUCCESS ||
        (refresh_seconds != 30 && refresh_seconds != 120 && refresh_seconds != 300))
        refresh_seconds = 120;
    size = sizeof(meter_placement);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"MeterPlacement", RRF_RT_REG_BINARY,
                     nullptr, &meter_placement, &size) != ERROR_SUCCESS ||
        size != sizeof(meter_placement) || meter_placement.mode > METER_RIGHT)
        meter_placement = {};
    SetCurrentProcessExplicitAppUserModelID(application_id);
    migrate_shortcut(FOLDERID_Programs, L"--show-usage", false);
    migrate_shortcut(FOLDERID_Startup, L"", true);
    const auto start = shortcut_path(FOLDERID_Programs);
    if (!shortcut_exists(start))
        create_shortcut(start, L"--show-usage");
}

unsigned settings_theme(void)
{
    if (!automatic_theme)
        return selected_theme;
    DWORD light = TRUE;
    DWORD size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light ? THEME_LIGHT : THEME_DARK;
}

BOOL settings_set_theme(unsigned index)
{
    if (index >= theme_count)
        return FALSE;
    const DWORD value = index;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"ThemeV3", REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS)
        return FALSE;
    selected_theme = value;
    return !automatic_theme || settings_toggle_theme_automatic();
}

BOOL settings_theme_is_dark(void)
{
    return is_dark_theme();
}

unsigned settings_speed_units(void)
{
    return speed_unit;
}

BOOL settings_set_speed_units(unsigned unit)
{
    if (unit > SPEED_BITS)
        return FALSE;
    const DWORD value = unit;
    if (value != speed_unit && RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"SpeedUnit",
                                               REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS)
        return FALSE;
    speed_unit = value;
    return TRUE;
}

void settings_format_speed(WCHAR *text, size_t capacity, double bytes_per_second)
{
    const wchar_t *const standards[][6]{
        {L"B/s", L"KB/s", L"MB/s", L"GB/s", L"TB/s", L"PB/s"},
        {L"b/s", L"kb/s", L"Mb/s", L"Gb/s", L"Tb/s", L"Pb/s"}
    };
    if (!(bytes_per_second >= 0) || !std::isfinite(bytes_per_second)) {
        swprintf(text, capacity, L"\u2014");
        return;
    }
    double rate = bytes_per_second * (speed_unit == SPEED_BITS ? 8.0 : 1.0);
    size_t unit = 0;
    while (rate >= 999.95 && unit + 1 < ARRAYSIZE(standards[0])) {
        rate /= 1000.0;
        ++unit;
    }
    const int precision = unit == 0 ? 0 : rate < 10 ? 2 : 1;
    swprintf(text, capacity, L"%.*f %ls", precision, rate, standards[speed_unit][unit]);
}

namespace {
INT_PTR CALLBACK speed_dialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (const auto colors = settings_dialog_colors(message, wparam, lparam))
        return colors;
    const auto combo = GetDlgItem(dialog, NETMETER_SPEED_UNIT);
    if (message == WM_INITDIALOG) {
        settings_style_dialog(dialog);
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"MB/s (megabytes per second)"));
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Mb/s (megabits per second)"));
        SendMessageW(combo, CB_SETCURSEL, speed_unit, 0);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wparam) == IDOK) {
        if (settings_set_speed_units(static_cast<unsigned>(SendMessageW(combo, CB_GETCURSEL, 0, 0))))
            EndDialog(dialog, IDOK);
        else
            MessageBoxW(dialog, L"Windows could not save the speed unit.", L"DexAura", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    return FALSE;
}
}

BOOL settings_edit_speed_units(HWND owner)
{
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(NETMETER_SPEED_DIALOG), owner,
                           speed_dialog, 0) == IDOK;
}

BOOL settings_graph_visible(void)
{
    return graph_enabled != 0;
}

BOOL settings_toggle_graph(void)
{
    const DWORD value = !graph_enabled;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"ShowGraph", REG_DWORD, &value, sizeof(value)) != ERROR_SUCCESS)
        return FALSE;
    graph_enabled = value;
    return TRUE;
}

ULONGLONG settings_daily_limit(void)
{
    return daily_limit;
}

BOOL settings_edit_daily_limit(HWND owner, ULONGLONG current_limit)
{
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(NETMETER_DAILY_DIALOG), owner, daily_dialog,
                           reinterpret_cast<LPARAM>(&current_limit)) == IDOK;
}

ULONGLONG prompt_app_quota(HWND owner, const std::wstring &name, ULONGLONG limit)
{
    AppLimitEdit edit{name, limit};
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(NETMETER_APP_LIMIT_DIALOG),
                                        owner, app_limit_dialog, reinterpret_cast<LPARAM>(&edit));
    return result == IDOK ? edit.value : 0;
}

BOOL settings_starts_at_sign_in(void)
{
    const auto path = shortcut_path(FOLDERID_Startup);
    if (shortcut_exists(path))
        return startup_approved();
    const auto legacy = shortcut_path(FOLDERID_Startup, legacy_shortcut_name);
    return legacy_shortcut_exists(legacy) && startup_approved(legacy_shortcut_name);
}

BOOL settings_toggle_startup(void)
{
    migrate_shortcut(FOLDERID_Startup, L"", true);
    const auto path = shortcut_path(FOLDERID_Startup);
    if (path.empty())
        return FALSE;
    if (shortcut_exists(path) && startup_approved())
        return remove_shortcut(path);
    const auto legacy = shortcut_path(FOLDERID_Startup, legacy_shortcut_name);
    if (legacy_shortcut_exists(legacy))
        return startup_approved(legacy_shortcut_name) && remove_shortcut(legacy);
    if (!create_shortcut(path, L""))
        return FALSE;
    if (!startup_approved() &&
        RegDeleteKeyValueW(HKEY_CURRENT_USER, startup_approval, shortcut_name) != ERROR_SUCCESS)
        return FALSE;
    return TRUE;
}

BOOL settings_theme_automatic(void)
{
    return automatic_theme != 0;
}

BOOL settings_toggle_theme_automatic(void)
{
    const DWORD next = !automatic_theme;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"AutomaticTheme", REG_DWORD,
                        &next, sizeof(next)) != ERROR_SUCCESS)
        return FALSE;
    automatic_theme = next;
    return TRUE;
}

MeterPlacement settings_meter_placement(void)
{
    return meter_placement;
}

BOOL settings_set_meter_placement(MeterPlacement next)
{
    if (next.mode > METER_RIGHT ||
        RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"MeterPlacement", REG_BINARY,
                        &next, sizeof(next)) != ERROR_SUCCESS)
        return FALSE;
    meter_placement = next;
    return TRUE;
}

namespace {
BOOL save_preference(const wchar_t *name, DWORD &stored, DWORD next)
{
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, name, REG_DWORD, &next, sizeof(next)) != ERROR_SUCCESS)
        return FALSE;
    stored = next;
    return TRUE;
}
}

unsigned settings_meter_font_size(void) { return meter_font_size; }
BOOL settings_set_meter_font_size(unsigned size)
{
    return size >= METER_FONT_MIN && size <= METER_FONT_MAX &&
           save_preference(L"MeterFontSize", meter_font_size, size);
}

BOOL settings_animations(void)
{
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return animations && enabled;
}

BOOL settings_toggle_animations(void)
{
    return save_preference(L"Animations", animations, !animations);
}

unsigned settings_refresh_seconds(void) { return refresh_seconds; }
BOOL settings_set_refresh_seconds(unsigned seconds)
{
    return (seconds == 30 || seconds == 120 || seconds == 300) &&
           save_preference(L"RefreshSeconds", refresh_seconds, seconds);
}

unsigned settings_meter_font_weight(void)
{
    return meter_font_weight;
}

BOOL settings_set_meter_font_weight(unsigned weight)
{
    if (weight > METER_WEIGHT_SEMIBOLD)
        return FALSE;
    const DWORD value = weight;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"MeterFontWeight", REG_DWORD,
                        &value, sizeof(value)) != ERROR_SUCCESS)
        return FALSE;
    meter_font_weight = value;
    return TRUE;
}
