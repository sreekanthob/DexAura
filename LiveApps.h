#pragma once
#include <windows.h>
#include <string>

constexpr int top_app_count = 3;

struct AppUsage {
    std::wstring identity;
    std::wstring name;
    std::wstring path;
    std::wstring app_id;
    bool package = false;
    ULONGLONG received = 0;
    ULONGLONG sent = 0;
};

enum class AppMonitorStatus { unavailable, starting, active, failed };

struct LiveApps {
    AppMonitorStatus status = AppMonitorStatus::unavailable;
    DWORD error = 0;
    ULONGLONG published_at = 0;
    AppUsage apps[top_app_count];
};

std::wstring app_identity_key(const std::wstring &identity);
bool app_is_ssh(const AppUsage &app);
bool app_is_chatgpt(const AppUsage &app);
bool app_has_custom_icon(const std::wstring &path);
std::wstring app_initial(const AppUsage &app);
AppUsage describe_process(DWORD pid);
AppUsage describe_usage_attribution(const std::wstring &identity, const std::wstring &display_name);
void read_live_apps(LiveApps &result);
void close_live_apps();
HANDLE install_live_collector(HWND owner);
bool app_limits_ready();
