#pragma once
#include <windows.h>
#include <cwchar>
#include "LiveApps.h"

inline constexpr wchar_t quota_key[] = L"Software\\NetMeter";
inline constexpr wchar_t quota_config[] = L"AppLimits";
inline constexpr wchar_t quota_traffic[] = L"AppLimitTraffic";
inline constexpr unsigned quota_slots = 24;

struct AppQuota {
    wchar_t identity[512];
    wchar_t name[80];
    ULONGLONG limit;
    ULONGLONG initial_received, initial_sent;
    DWORD initial_day;
    DWORD allowed_day;
    BOOL package;
};

struct QuotaSettings {
    DWORD version = 1;
    DWORD count = 0;
    AppQuota entries[quota_slots]{};
};

struct QuotaUsage {
    wchar_t identity[512];
    ULONGLONG received, sent, initial_received, initial_sent;
    DWORD error;
    BOOL blocked;
};

struct QuotaTraffic {
    DWORD day, count;
    QuotaUsage entries[quota_slots];
};

inline DWORD quota_day()
{
    SYSTEMTIME local;
    GetLocalTime(&local);
    return local.wYear * 10000 + local.wMonth * 100 + local.wDay;
}

inline bool app_quota_supported(const AppUsage &app)
{
    if (app.identity.empty() || app.identity.size() >= 512)
        return false;
    if (app.package)
        return app.identity.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_") ==
            std::wstring::npos;
    const auto &path = app.identity;
    if (path.size() < 8 || path[1] != L':' || path[2] != L'\\' ||
        _wcsicmp(path.c_str() + path.size() - 4, L".exe") || path.find(L"\\..\\") != std::wstring::npos)
        return false;
    wchar_t windows[MAX_PATH];
    const UINT length = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    const auto leaf = path.c_str() + path.find_last_of(L'\\') + 1;
    return length && length < ARRAYSIZE(windows) &&
           (_wcsnicmp(path.c_str(), windows, length) || path[length] != L'\\') &&
           _wcsnicmp(leaf, L"NetMeter", 8) &&
           _wcsicmp(leaf, L"DexAura.exe");
}

inline QuotaSettings read_app_quotas()
{
    QuotaSettings result;
    DWORD size = sizeof(result);
    if (RegGetValueW(HKEY_CURRENT_USER, quota_key, quota_config, RRF_RT_REG_BINARY,
                     nullptr, &result, &size) != ERROR_SUCCESS || size != sizeof(result) ||
        result.version != 1 || result.count > quota_slots)
        return {};
    for (DWORD i = 0; i < result.count; ++i) {
        const auto &entry = result.entries[i];
        if (entry.identity[ARRAYSIZE(entry.identity) - 1] || entry.name[ARRAYSIZE(entry.name) - 1] ||
            !entry.identity[0] || !entry.limit)
            return {};
    }
    return result;
}

inline QuotaTraffic read_quota_traffic()
{
    QuotaTraffic result{};
    DWORD size = sizeof(result);
    if (RegGetValueW(HKEY_CURRENT_USER, quota_key, quota_traffic, RRF_RT_REG_BINARY, nullptr,
                     &result, &size) != ERROR_SUCCESS || size != sizeof(result) ||
        result.day != quota_day() || result.count > quota_slots)
        return {};
    for (DWORD i = 0; i < result.count; ++i)
        if (result.entries[i].identity[ARRAYSIZE(result.entries[i].identity) - 1])
            return {};
    return result;
}

inline AppQuota *find_app_quota(QuotaSettings &settings, const wchar_t *identity)
{
    for (DWORD i = 0; i < settings.count; ++i)
        if (!_wcsicmp(settings.entries[i].identity, identity))
            return &settings.entries[i];
    return nullptr;
}

inline const QuotaUsage *find_quota_usage(const QuotaTraffic &traffic, const wchar_t *identity)
{
    for (DWORD i = 0; i < traffic.count; ++i)
        if (!_wcsicmp(traffic.entries[i].identity, identity))
            return &traffic.entries[i];
    return nullptr;
}

ULONGLONG prompt_app_quota(HWND owner, const std::wstring &name, ULONGLONG limit);
