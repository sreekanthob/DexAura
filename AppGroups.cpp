#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <unordered_map>
#include <vector>
#include "AppGroups.h"

namespace {
bool starts_with(const std::wstring &value, const std::wstring &prefix)
{
    return value.rfind(prefix, 0) == 0;
}

std::wstring environment(const wchar_t *name)
{
    wchar_t path[1024];
    const auto length = GetEnvironmentVariableW(name, path, ARRAYSIZE(path));
    return length && length < ARRAYSIZE(path) ? std::wstring(path, length) : L"";
}

AppUsage installed_antigravity()
{
    for (const auto &base : {environment(L"LOCALAPPDATA") + L"\\Programs", environment(L"ProgramFiles")}) {
        for (const auto *name : {L"Antigravity IDE", L"Antigravity"}) {
            const auto path = base + L"\\" + name + L"\\" + name + L".exe";
            const auto attributes = GetFileAttributesW(path.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
                return describe_usage_attribution(path, L"Antigravity");
        }
    }
    return {};
}

BOOL CALLBACK add_window_process(HWND window, LPARAM context)
{
    if (IsWindowVisible(window) && !GetWindow(window, GW_OWNER) &&
        !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) {
        DWORD pid;
        if (GetWindowThreadProcessId(window, &pid))
            reinterpret_cast<std::unordered_map<DWORD, bool> *>(context)->try_emplace(pid, true);
    }
    return TRUE;
}

bool can_group_path(const AppUsage &child, const AppUsage &parent, const std::wstring &windows)
{
    if (child.path.empty() || parent.path.empty() ||
        (child.package && _wcsicmp(child.identity.c_str(), parent.identity.c_str())))
        return false;
    const auto root = app_identity_key(parent.path);
    const auto separator = root.find_last_of(L'\\');
    if (separator == std::wstring::npos || separator <= 2 || starts_with(root, windows))
        return false;
    return starts_with(app_identity_key(child.path), root.substr(0, separator + 1));
}
}

AppParents discover_app_parents()
{
    AppParents result;
    // Windows keeps history by executable. Antigravity installs this helper
    // outside its own program directory, including when the IDE is closed.
    const auto home = environment(L"USERPROFILE");
    if (auto parent = installed_antigravity(); !home.empty() && !parent.identity.empty())
        result.emplace(app_identity_key(home + L"\\.gemini\\bin\\agy.exe"), std::move(parent));

    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return result;
    std::unordered_map<DWORD, std::vector<DWORD>> children;
    PROCESSENTRY32W item{};
    item.dwSize = sizeof(item);
    DWORD session = 0, own_session = 0;
    const bool have_session = ProcessIdToSessionId(GetCurrentProcessId(), &own_session) != FALSE;
    for (BOOL valid = Process32FirstW(snapshot, &item); valid; valid = Process32NextW(snapshot, &item)) {
        if (have_session && ProcessIdToSessionId(item.th32ProcessID, &session) && session == own_session &&
            item.th32ProcessID != item.th32ParentProcessID)
            children[item.th32ParentProcessID].push_back(item.th32ProcessID);
    }
    CloseHandle(snapshot);
    std::unordered_map<DWORD, bool> windows;
    EnumWindows(add_window_process, reinterpret_cast<LPARAM>(&windows));
    const auto system_root = app_identity_key(environment(L"WINDIR") + L"\\");
    std::unordered_map<std::wstring, bool> ambiguous;
    for (const auto &window : windows) {
        const DWORD pid = window.first;
        const auto entries = children.find(pid);
        if (entries == children.end())
            continue;
        const auto parent = describe_process(pid);
        if (!can_group_path(parent, parent, system_root))
            continue;
        const auto parent_key = app_identity_key(parent.identity);
        auto pending = entries->second;
        std::unordered_map<DWORD, bool> visited{{pid, true}};
        while (!pending.empty()) {
            const auto child_pid = pending.back();
            pending.pop_back();
            if (!visited.try_emplace(child_pid, true).second || windows.count(child_pid))
                continue;
            const auto child = describe_process(child_pid);
            if (!can_group_path(child, parent, system_root))
                continue;
            const auto key = app_identity_key(child.identity);
            if (key != parent_key && !ambiguous.count(key)) {
                auto [found, inserted] = result.try_emplace(key, parent);
                if (!inserted && app_identity_key(found->second.identity) != parent_key) {
                    result.erase(found);
                    ambiguous.try_emplace(key, true);
                }
            }
            if (const auto next = children.find(child_pid); next != children.end())
                pending.insert(pending.end(), next->second.begin(), next->second.end());
        }
    }
    return result;
}
