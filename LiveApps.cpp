#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#include <algorithm>
#include <cwctype>
#include <unordered_map>
#include <vector>
#include "LiveProtocol.h"
#include "LiveApps.h"

namespace {
HANDLE request_signal;
HANDLE mapping;
const LiveFrame *shared_rates;
bool new_collector;

bool open_collector(const wchar_t *event, const wchar_t *rates)
{
    request_signal = OpenEventW(EVENT_MODIFY_STATE, FALSE, event);
    if (request_signal)
        mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, rates);
    if (mapping)
        shared_rates = static_cast<const LiveFrame *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(LiveFrame)));
    if (!shared_rates)
        close_live_apps();
    return shared_rates != nullptr;
}

bool connect_collector()
{
    if (shared_rates &&
        (new_collector ? GetTickCount64() - shared_rates->published < 10000 : !app_limits_ready()))
        return true;
    close_live_apps();
    new_collector = open_collector(demand_name, mapping_name);
    return new_collector || open_collector(legacy_demand, legacy_mapping);
}

bool read_snapshot(LiveFrame &frame)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        const LONG before = shared_rates->sequence;
        MemoryBarrier();
        if (before & 1)
            continue;
        memcpy(&frame, shared_rates, sizeof(frame));
        MemoryBarrier();
        if (before == shared_rates->sequence && frame.version == live_protocol &&
            frame.count <= live_slots)
            return true;
    }
    return false;
}

} // namespace

bool app_limits_ready()
{
    HANDLE object = OpenFileMappingW(FILE_MAP_READ, FALSE, mapping_name);
    if (!object)
        return false;
    const auto *frame = static_cast<const LiveFrame *>(MapViewOfFile(object, FILE_MAP_READ, 0, 0, sizeof(LiveFrame)));
    const bool active = frame && frame->version == live_protocol &&
                        frame->state != LiveState::failed && GetTickCount64() - frame->published < 10000;
    if (frame)
        UnmapViewOfFile(frame);
    CloseHandle(object);
    return active;
}

std::wstring app_identity_key(const std::wstring &value)
{
    auto lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(towlower(ch)); });
    return lower;
}

bool app_is_ssh(const AppUsage &app)
{
    const auto leaf = app.path.substr(app.path.find_last_of(L'\\') + 1);
    return _wcsicmp(leaf.c_str(), L"ssh.exe") == 0 || _wcsicmp(app.name.c_str(), L"ssh") == 0;
}

bool app_is_chatgpt(const AppUsage &app)
{
    if (_wcsicmp(app.name.c_str(), L"ChatGPT") == 0)
        return true;
    const auto identity = app_identity_key(app.identity);
    return app.package && identity.rfind(L"openai", 0) == 0 &&
           identity.find(L"chatgpt") != std::wstring::npos;
}

bool app_has_custom_icon(const std::wstring &path)
{
    if (path.empty())
        return false;
    SHFILEINFOW actual{}, generic{};
    return SHGetFileInfoW(path.c_str(), 0, &actual, sizeof(actual), SHGFI_SYSICONINDEX) &&
           (!SHGetFileInfoW(L"program.exe", FILE_ATTRIBUTE_NORMAL, &generic, sizeof(generic),
                            SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) || actual.iIcon != generic.iIcon);
}

std::wstring app_initial(const AppUsage &app)
{
    if (app_is_ssh(app)) return L"\u203a_";
    if (app_is_chatgpt(app)) return L"AI";
    return app.name.empty() ? L"?" : app.name.substr(0, 1);
}

AppUsage describe_process(DWORD pid)
{
    AppUsage app;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return app;
    wchar_t image[32768];
    DWORD size = ARRAYSIZE(image);
    if (QueryFullProcessImageNameW(process, 0, image, &size)) {
        app.path.assign(image, size);
        app.identity = app.path;
        app.name = app.path.substr(app.path.find_last_of(L'\\') + 1);
        if (app.name.size() > 4 && _wcsicmp(app.name.c_str() + app.name.size() - 4, L".exe") == 0)
            app.name.resize(app.name.size() - 4);
    }
    wchar_t family[MAX_PATH];
    UINT32 family_size = ARRAYSIZE(family);
    if (GetPackageFamilyName(process, &family_size, family) == ERROR_SUCCESS) {
        app.package = true;
        app.identity = family;
        app.name = app.identity.substr(0, app.identity.find(L'_'));
        auto last_dot = app.name.find_last_of(L'.');
        if (last_dot != std::wstring::npos)
            app.name.erase(0, last_dot + 1);
        wchar_t app_id[MAX_PATH];
        UINT32 id_size = ARRAYSIZE(app_id);
        if (GetApplicationUserModelId(process, &id_size, app_id) == ERROR_SUCCESS)
            app.app_id = app_id;
    }
    CloseHandle(process);
    if (!app.name.empty())
        app.name[0] = static_cast<wchar_t>(towupper(app.name[0]));
    return app;
}

AppUsage describe_usage_attribution(const std::wstring &identity, const std::wstring &display_name)
{
    AppUsage app;
    const bool path = identity.find(L'\\') != std::wstring::npos;
    app.package = !path && identity.find(L'_') != std::wstring::npos;
    if (!path && !app.package)
        return app;
    app.identity = identity;
    app.name = display_name;
    if (path) {
        app.path = identity;
        if (identity.rfind(L"\\", 0) == 0) {
            wchar_t drives[128], device[1024];
            const DWORD length = GetLogicalDriveStringsW(ARRAYSIZE(drives), drives);
            if (length && length < ARRAYSIZE(drives))
                for (auto *drive = drives; *drive; drive += wcslen(drive) + 1) {
                    wchar_t volume[]{drive[0], L':', L'\0'};
                    if (!QueryDosDeviceW(volume, device, ARRAYSIZE(device)))
                        continue;
                    const size_t prefix = wcslen(device);
                    if (identity.size() > prefix && identity[prefix] == L'\\' &&
                        _wcsnicmp(identity.c_str(), device, prefix) == 0) {
                        app.path = volume + identity.substr(prefix);
                        break;
                    }
                }
        }
        app.identity = app.path;
        if (app.name.empty() || app.name.find(L'\\') != std::wstring::npos)
            app.name = app.path.substr(app.path.find_last_of(L'\\') + 1);
        if (app.name.size() > 4 && _wcsicmp(app.name.c_str() + app.name.size() - 4, L".exe") == 0)
            app.name.resize(app.name.size() - 4);
    } else {
        const auto bang = app.identity.find(L'!');
        if (bang != std::wstring::npos) {
            app.app_id = app.identity;
            app.identity.resize(bang);
        }
        if (app.name.empty() || app.name == identity) {
            app.name = app.identity.substr(0, app.identity.find(L'_'));
            const auto dot = app.name.find_last_of(L'.');
            if (dot != std::wstring::npos)
                app.name.erase(0, dot + 1);
        }
    }
    if (!app.name.empty())
        app.name[0] = static_cast<wchar_t>(towupper(app.name[0]));
    return app;
}

namespace {
void rank_apps(const LiveFrame &frame, LiveApps &result)
{
    std::unordered_map<std::wstring, AppUsage> totals;
    for (DWORD index = 0; index < frame.count; ++index) {
        const auto &entry = frame.processes[index];
        auto app = describe_process(entry.pid);
        if (app.identity.empty())
            continue;
        auto id = app_identity_key(app.identity);
        auto &total = totals.try_emplace(std::move(id), std::move(app)).first->second;
        total.sent += entry.sent;
        total.received += entry.received;
    }
    std::vector<AppUsage *> ranked;
    ranked.reserve(totals.size());
    for (auto &entry : totals) {
        auto &app = entry.second;
        app.sent = app.sent * 1000 / frame.sample_ms;
        app.received = app.received * 1000 / frame.sample_ms;
        ranked.push_back(&app);
    }
    auto total = [](const AppUsage *app) { return app->sent + app->received; };
    auto end = ranked.begin() + (std::min)(ranked.size(), size_t(top_app_count));
    std::partial_sort(ranked.begin(), end, ranked.end(), [&](const auto *left, const auto *right) {
        return total(left) != total(right) ? total(left) > total(right) : left->identity < right->identity;
    });
    for (auto position = ranked.begin(); position != end && total(*position); ++position)
        result.apps[position - ranked.begin()] = **position;
}
} // namespace

void read_live_apps(LiveApps &result)
{
    if (!connect_collector()) {
        result = {};
        return;
    }
    SetEvent(request_signal);
    LiveFrame frame;
    if (!read_snapshot(frame) || frame.state == LiveState::idle || frame.state == LiveState::starting) {
        result = {};
        result.status = AppMonitorStatus::starting;
    } else if (frame.state == LiveState::failed) {
        result = {};
        result.status = AppMonitorStatus::failed;
        result.error = frame.error;
    } else if (frame.state == LiveState::running && frame.sample_ms && GetTickCount64() - frame.published < 3600) {
        if (result.published_at == frame.published)
            return;
        result = {};
        result.status = AppMonitorStatus::active;
        result.published_at = frame.published;
        rank_apps(frame, result);
    } else {
        result = {};
        close_live_apps();
    }
}

void close_live_apps()
{
    if (shared_rates)
        UnmapViewOfFile(shared_rates);
    if (mapping)
        CloseHandle(mapping);
    if (request_signal)
        CloseHandle(request_signal);
    shared_rates = nullptr;
    mapping = request_signal = nullptr;
    new_collector = false;
}

HANDLE install_live_collector(HWND owner)
{
    wchar_t path[32768];
    DWORD count = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    auto *name = count && count < ARRAYSIZE(path) ? wcsrchr(path, L'\\') : nullptr;
    if (!name || name - path + ARRAYSIZE(collector_exe) >= ARRAYSIZE(path))
        return nullptr;
    wcscpy(name + 1, collector_exe);
    wchar_t system[MAX_PATH];
    if (!GetSystemDirectoryW(system, ARRAYSIZE(system)))
        return nullptr;
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS;
    launch.hwnd = owner;
    launch.lpVerb = L"runas";
    launch.lpFile = path;
    launch.lpParameters = L"--install";
    launch.lpDirectory = system;
    launch.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&launch) ? launch.hProcess : nullptr;
}
