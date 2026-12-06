#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <wtsapi32.h>
#include <algorithm>
#include <climits>
#include <unordered_map>
#include "Activity.h"

namespace {
constexpr ULONGLONG second = 10000000;
constexpr DWORD ledger_magic = 0x31544d4e;
constexpr size_t maximum_apps = 1024;
constexpr size_t no_app = SIZE_MAX;
constexpr wchar_t settings_path[] = L"Software\\NetMeter";
constexpr wchar_t activity_value[] = L"ActivityTodayV1";
constexpr wchar_t activity_days[] = L"Software\\NetMeter\\ActivityDays";
constexpr wchar_t screen_history[] = L"Software\\NetMeter\\WindowsScreenHistory";
constexpr ULONGLONG hour = 3600 * second;
constexpr GUID session_display{0x2b84c20e, 0xad23, 0x4ddf, {0x93, 0xdb, 0x05, 0xff, 0xbd, 0x7e, 0xfc, 0xa5}};
constexpr GUID console_display{0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

struct Header {
    ULONGLONG screen = 0;
    DWORD day = 0;
    DWORD magic = ledger_magic;
    DWORD count = 0;
};

std::vector<AppTime> apps;
std::array<ULONGLONG, 24> screen_hours;
std::array<ULONGLONG, 24> estimated_hours;
bool has_today_estimate;
std::unordered_map<std::wstring, size_t> indices;
Header ledger;
ULONGLONG last_tick, last_saved;
size_t foreground_app = no_app;
HWND owner;
HWND active_window;
HPOWERNOTIFY display_notification, console_notification;
HWINEVENTHOOK foreground_events;
bool display_on = true, unlocked = true, session_connected = true, dirty;
bool session_registered, received_session_display;
DWORD active_pid;
ULONGLONG last_resolution;

DWORD calendar_day(const SYSTEMTIME &time)
{
    return time.wYear * 10000 + time.wMonth * 100 + time.wDay;
}

template <class T>
void append_number(std::vector<BYTE> &bytes, T value)
{
    const auto *raw = reinterpret_cast<const BYTE *>(&value);
    bytes.insert(bytes.end(), raw, raw + sizeof(value));
}

void append_string(std::vector<BYTE> &bytes, const std::wstring &value)
{
    append_number(bytes, static_cast<DWORD>(value.size()));
    const auto *raw = reinterpret_cast<const BYTE *>(value.data());
    bytes.insert(bytes.end(), raw, raw + value.size() * sizeof(wchar_t));
}

struct Reader {
    const BYTE *data;
    size_t remaining;

    bool take(void *output, size_t length) {
        if (length > remaining)
            return false;
        memcpy(output, data, length);
        data += length;
        remaining -= length;
        return true;
    }
    bool text(std::wstring &output) {
        DWORD size;
        if (!take(&size, sizeof(size)) || size > 32768 || size > remaining / sizeof(wchar_t))
            return false;
        output.resize(size);
        return take(output.data(), size * sizeof(wchar_t));
    }
};

bool read_day(const wchar_t *path, const wchar_t *value, Header &saved, std::vector<AppTime> &loaded,
              std::array<ULONGLONG, 24> &hours)
{
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, path, value, RRF_RT_REG_BINARY, nullptr,
                     nullptr, &bytes) != ERROR_SUCCESS || !bytes || bytes > 1048576)
        return false;
    std::vector<BYTE> stored(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, path, value, RRF_RT_REG_BINARY, nullptr,
                     stored.data(), &bytes) != ERROR_SUCCESS)
        return false;
    Reader input{stored.data(), bytes};
    if (!input.take(&saved.screen, sizeof(saved.screen)) || !input.take(&saved.day, sizeof(saved.day)) ||
        !input.take(&saved.magic, sizeof(saved.magic)) || !input.take(&saved.count, sizeof(saved.count)) ||
        saved.magic != ledger_magic || saved.count > maximum_apps ||
        saved.screen > 25 * 3600 * second)
        return false;
    std::vector<AppTime> entries;
    for (DWORD i = 0; i < saved.count; ++i) {
        AppTime entry;
        DWORD package;
        if (!input.take(&entry.ticks, sizeof(entry.ticks)) || !input.take(&package, sizeof(package)) ||
            !input.text(entry.app.identity) || !input.text(entry.app.name) ||
            !input.text(entry.app.path) || !input.text(entry.app.app_id) ||
            entry.app.identity.empty() || entry.ticks > saved.screen || package > 1)
            return false;
        entry.app.package = package != 0;
        entries.push_back(std::move(entry));
    }
    if (input.remaining && !input.take(hours.data(), sizeof(hours)))
        return false;
    loaded = std::move(entries);
    return true;
}

void day_value(DWORD day, wchar_t (&value)[16])
{
    swprintf(value, ARRAYSIZE(value), L"%08lu", static_cast<unsigned long>(day));
}

bool read_estimate(const wchar_t *value, std::array<ULONGLONG, 24> &hours)
{
    DWORD length = sizeof(hours);
    if (RegGetValueW(HKEY_CURRENT_USER, screen_history, value, RRF_RT_REG_BINARY,
                    nullptr, hours.data(), &length) != ERROR_SUCCESS || length != sizeof(hours)) {
        hours = {};
        return false;
    }
    for (auto &ticks : hours)
        ticks = (std::min)(ticks, hour);
    return true;
}

bool write_day(const Header &header, const std::vector<AppTime> &entries,
               const std::array<ULONGLONG, 24> &hours)
{
    std::vector<BYTE> bytes;
    append_number(bytes, header.screen);
    append_number(bytes, header.day);
    append_number(bytes, header.magic);
    append_number(bytes, static_cast<DWORD>(entries.size()));
    for (const auto &entry : entries) {
        append_number(bytes, entry.ticks);
        append_number(bytes, static_cast<DWORD>(entry.app.package));
        append_string(bytes, entry.app.identity);
        append_string(bytes, entry.app.name);
        append_string(bytes, entry.app.path);
        append_string(bytes, entry.app.app_id);
    }
    for (const auto ticks : hours)
        append_number(bytes, ticks);
    wchar_t value[16];
    day_value(header.day, value);
    return RegSetKeyValueW(HKEY_CURRENT_USER, activity_days, value, REG_BINARY,
                           bytes.data(), static_cast<DWORD>(bytes.size())) == ERROR_SUCCESS;
}

void load()
{
    wchar_t value[16];
    day_value(ledger.day, value);
    Header saved;
    std::vector<AppTime> loaded;
    std::array<ULONGLONG, 24> hours{};
    bool found_today = read_day(activity_days, value, saved, loaded, hours) && saved.day == ledger.day;
    if (!found_today) {
        Header legacy;
        hours = {};
        if (read_day(settings_path, activity_value, legacy, loaded, hours)) {
            wchar_t legacy_name[16];
            day_value(legacy.day, legacy_name);
            // Migrate once without overwriting history already collected by this version.
            DWORD existing_size = 0;
            if (RegGetValueW(HKEY_CURRENT_USER, activity_days, legacy_name, RRF_RT_REG_BINARY,
                             nullptr, nullptr, &existing_size) == ERROR_FILE_NOT_FOUND)
                write_day(legacy, loaded, hours);
            if (legacy.day == ledger.day) {
                saved = legacy;
                found_today = true;
            }
        }
    }
    if (found_today) {
        ledger = saved;
        apps = std::move(loaded);
        screen_hours = hours;
        for (size_t i = 0; i < apps.size(); ++i)
            indices.emplace(app_identity_key(apps[i].app.identity), i);
    }
}

void save()
{
    if (!dirty)
        return;
    if (write_day(ledger, apps, screen_hours))
        dirty = false;
    last_saved = last_tick;
}

BOOL CALLBACK find_hosted_app(HWND window, LPARAM data)
{
    auto &pid = *reinterpret_cast<DWORD *>(data);
    DWORD child = 0;
    GetWindowThreadProcessId(window, &child);
    if (!child || child == pid || !IsWindowVisible(window))
        return TRUE;
    pid = child;
    return FALSE;
}

void set_foreground(HWND window)
{
    active_window = window;
    active_pid = 0;
    last_resolution = GetTickCount64();
    foreground_app = no_app;
    if (!window || !unlocked || !session_connected || window == GetShellWindow() || window == GetDesktopWindow())
        return;
    wchar_t cls[64] = {};
    GetClassNameW(window, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"NetMeter.TaskbarOverlay") == 0)
        return;
    DWORD pid = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &pid);
    const bool hosted = wcscmp(cls, L"ApplicationFrameWindow") == 0;
    GUITHREADINFO gui{sizeof(gui), 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, {}};
    if (thread && GetGUIThreadInfo(thread, &gui) && gui.hwndFocus && IsWindowVisible(gui.hwndFocus)) {
        const auto focused_root = GetAncestor(gui.hwndFocus, GA_ROOT);
        if (focused_root == window || GetAncestor(focused_root, GA_ROOTOWNER) == GetAncestor(window, GA_ROOTOWNER)) {
            DWORD focused_pid = 0;
            if (GetWindowThreadProcessId(gui.hwndFocus, &focused_pid) && focused_pid)
                pid = focused_pid;
        }
    }
    if (hosted) {
        DWORD host_pid = 0;
        GetWindowThreadProcessId(window, &host_pid);
        if (pid == host_pid)
            EnumChildWindows(window, find_hosted_app, reinterpret_cast<LPARAM>(&pid));
    }
    if (!pid)
        return;
    auto app = describe_process(pid);
    if (app.identity.empty())
        return;
    active_pid = pid;
    auto key = app_identity_key(app.identity);
    auto found = indices.find(key);
    if (found != indices.end()) {
        foreground_app = found->second;
    } else if (apps.size() < maximum_apps) {
        foreground_app = apps.size();
        indices.emplace(std::move(key), foreground_app);
        apps.push_back({std::move(app), 0});
    }
}

void advance(DWORD event_age = 0)
{
    ULONGLONG now;
    if (!QueryUnbiasedInterruptTime(&now))
        return;
    const ULONGLONG delay = static_cast<ULONGLONG>(event_age) * 10000;
    // Attribute queued focus events at their recorded time within this sample.
    if (delay && delay < second && now > delay && now - delay >= last_tick)
        now -= delay;
    ULONGLONG elapsed = last_tick && now >= last_tick ? now - last_tick : 0;
    last_tick = now;
    SYSTEMTIME local;
    GetLocalTime(&local);
    const DWORD day = calendar_day(local);
    const auto since_midnight = (local.wHour * 3600ULL + local.wMinute * 60ULL + local.wSecond) * second +
                                local.wMilliseconds * 10000ULL;
    if (day != ledger.day) {
        if (display_on && session_connected && elapsed > since_midnight) {
            const auto previous = (std::min)(elapsed - since_midnight, hour);
            ledger.screen += previous;
            screen_hours.back() += previous;
            if (unlocked && foreground_app != no_app)
                apps[foreground_app].ticks += previous;
            dirty = true;
        }
        save();
        ledger = {};
        ledger.day = day;
        screen_hours = {};
        wchar_t value[16];
        day_value(day, value);
        has_today_estimate = read_estimate(value, estimated_hours);
        apps.clear();
        indices.clear();
        load();
        set_foreground(active_window);
        dirty = true;
        elapsed = (std::min)(elapsed, since_midnight);
    }
    if (display_on && session_connected && elapsed) {
        ledger.screen += elapsed;
        const auto start = since_midnight - (std::min)(since_midnight, elapsed);
        for (auto cursor = start; cursor < since_midnight;) {
            const auto index = cursor / hour;
            const auto boundary = (std::min)((index + 1) * hour, since_midnight);
            screen_hours[index] += boundary - cursor;
            cursor = boundary;
        }
        if (unlocked && foreground_app != no_app)
            apps[foreground_app].ticks += elapsed;
        dirty = true;
    }
}

void CALLBACK foreground_changed(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG, DWORD, DWORD when)
{
    if (object == OBJID_WINDOW && window != active_window) {
        advance(GetTickCount() - when);
        set_foreground(window);
    }
}
}

void activity_start(HWND window)
{
    owner = window;
    SYSTEMTIME local;
    GetLocalTime(&local);
    ledger.day = calendar_day(local);
    load();
    wchar_t value[16];
    day_value(ledger.day, value);
    has_today_estimate = read_estimate(value, estimated_hours);
    dirty = true;
    QueryUnbiasedInterruptTime(&last_tick);
    last_saved = last_tick;
    display_notification = RegisterPowerSettingNotification(window, &session_display, DEVICE_NOTIFY_WINDOW_HANDLE);
    console_notification = RegisterPowerSettingNotification(window, &console_display, DEVICE_NOTIFY_WINDOW_HANDLE);
    session_registered = WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION) != FALSE;
    PWSTR session;
    DWORD bytes;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx,
                                    &session, &bytes)) {
        const auto *info = reinterpret_cast<const WTSINFOEXW *>(session);
        if (bytes >= sizeof(*info) && info->Level == 1) {
            const auto &status = info->Data.WTSInfoExLevel1;
            unlocked = status.SessionFlags != WTS_SESSIONSTATE_LOCK;
            session_connected = status.SessionState != WTSDisconnected;
        }
        WTSFreeMemory(session);
    }
    set_foreground(GetForegroundWindow());
    foreground_events = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                       foreground_changed, 0, 0, WINEVENT_OUTOFCONTEXT);
}

void activity_tick(void)
{
    advance();
    HWND foreground = GetForegroundWindow();
    if (active_window != foreground || (foreground && !active_pid && unlocked && session_connected &&
                                          GetTickCount64() - last_resolution >= 5000))
        set_foreground(foreground);
    if (last_tick - last_saved >= 60 * second)
        save();
}

void activity_power(WPARAM event, LPARAM data)
{
    if (event == PBT_POWERSETTINGCHANGE && data) {
        const auto *change = reinterpret_cast<const POWERBROADCAST_SETTING *>(data);
        if (change->DataLength == sizeof(DWORD) && (change->PowerSetting == session_display ||
            (!received_session_display && change->PowerSetting == console_display))) {
            DWORD state;
            memcpy(&state, change->Data, sizeof(state));
            received_session_display |= change->PowerSetting == session_display;
            advance();
            display_on = state == 1 || state == 2;
            save();
        }
    } else if (event == PBT_APMSUSPEND || event == PBT_APMRESUMESUSPEND) {
        advance();
        display_on = event == PBT_APMRESUMESUSPEND;
        save();
    }
}

void activity_session(WPARAM event)
{
    advance();
    switch (event) {
    case WTS_SESSION_LOCK: unlocked = false; break;
    case WTS_SESSION_UNLOCK: unlocked = true; break;
    case WTS_CONSOLE_DISCONNECT:
    case WTS_REMOTE_DISCONNECT: session_connected = false; break;
    case WTS_CONSOLE_CONNECT:
    case WTS_REMOTE_CONNECT: session_connected = true; break;
    default: return;
    }
    set_foreground(GetForegroundWindow());
    save();
}

void activity_save(void)
{
    advance();
    save();
}

void activity_stop(void)
{
    if (!owner)
        return;
    activity_save();
    if (foreground_events)
        UnhookWinEvent(foreground_events);
    if (display_notification)
        UnregisterPowerSettingNotification(display_notification);
    if (console_notification)
        UnregisterPowerSettingNotification(console_notification);
    if (session_registered)
        WTSUnRegisterSessionNotification(owner);
    owner = nullptr;
}

std::vector<DWORD> activity_recorded_days()
{
    std::vector<DWORD> days{ledger.day};
    for (const auto *path : {activity_days, screen_history}) {
        HKEY key{};
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
            continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[32]{};
            DWORD length = ARRAYSIZE(name);
            const auto status = RegEnumValueW(key, i, name, &length, nullptr, nullptr, nullptr, nullptr);
            if (status == ERROR_NO_MORE_ITEMS)
                break;
            if (status == ERROR_SUCCESS && length == 8 && wcsspn(name, L"0123456789") == 8)
                days.push_back(wcstoul(name, nullptr, 10));
        }
        RegCloseKey(key);
    }
    std::sort(days.begin(), days.end());
    days.erase(std::unique(days.begin(), days.end()), days.end());
    return days;
}

DayActivity activity_day(DWORD day)
{
    DayActivity result;
    wchar_t value[16];
    day_value(day, value);
    ULONGLONG measured = 0;
    if (day == ledger.day) {
        measured = ledger.screen;
        result.measured = screen_hours;
        result.estimated = estimated_hours;
        result.has_estimate = has_today_estimate;
        result.apps = apps;
        result.tracked = true;
    } else {
        Header saved;
        result.tracked = read_day(activity_days, value, saved, result.apps, result.measured) && saved.day == day;
        if (result.tracked)
            measured = saved.screen;
        result.has_estimate = read_estimate(value, result.estimated);
    }
    ULONGLONG combined = 0;
    if (result.has_estimate)
        for (size_t i = 0; i < result.estimated.size(); ++i)
            combined += result.estimated[i] + result.measured[i];
    // The old same-day ledger has no timestamps. Use it as a lower bound, never add it to Windows history.
    result.screen = (std::max)(measured, combined);
    return result;
}

ULONGLONG activity_screen_seconds(bool *estimated)
{
    if (estimated)
        *estimated = has_today_estimate;
    ULONGLONG combined = 0;
    if (has_today_estimate)
        for (size_t i = 0; i < estimated_hours.size(); ++i)
            combined += estimated_hours[i] + screen_hours[i];
    return (std::max)(ledger.screen, combined) / second;
}

std::wstring format_activity_time(ULONGLONG seconds)
{
    wchar_t text[56];
    if (seconds >= 3600)
        swprintf(text, ARRAYSIZE(text), L"%llu h %02llu m", seconds / 3600, seconds / 60 % 60);
    else if (seconds >= 60)
        swprintf(text, ARRAYSIZE(text), L"%llu m %02llu s", seconds / 60, seconds % 60);
    else
        swprintf(text, ARRAYSIZE(text), L"%llu s", seconds);
    return text;
}
