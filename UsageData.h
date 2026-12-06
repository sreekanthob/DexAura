#pragma once
#include <windows.h>
#include <memory>
#include <vector>
#include "AppGroups.h"
#include "Usage.h"

constexpr UINT daily_apps_ready = WM_APP + 4;
constexpr unsigned long long default_daily_bytes = 10000000000;

struct UsageSnapshot {
    unsigned long long received = 0;
    unsigned long long sent = 0;
    DWORD local_day = 0;
    bool available = false;
    bool partial = false;
    bool provisional = false;
    bool estimated = false;
};

struct DailyAppsSnapshot {
    DWORD local_day = 0;
    int days = 1;
    int days_per_bin = 1;
    DWORD end_day = 0;
    unsigned request_id = 0;
    bool available = false;
    bool partial = false;
    bool provisional = false;
    bool chart_partial = false;
    bool apps_available = false;
    bool apps_partial = true;
    struct Traffic {
        ULONGLONG received = 0;
        ULONGLONG sent = 0;
    } total;
    std::vector<Traffic> timeline;
    std::vector<bool> recorded;
    std::vector<AppUsage> apps;
    std::shared_ptr<const AppParents> parents;
};

constexpr int windows_usage_days = 59;
DWORD usage_local_day();
DWORD usage_day_number(const SYSTEMTIME &date);
SYSTEMTIME usage_calendar_date(DWORD day, int offset = 0);
int usage_calendar_distance(DWORD newer, DWORD older);
void request_usage_archive();
DWORD oldest_network_usage_day();
UsageSnapshot latest_meter_usage();
bool request_usage(HWND destination, const UsageSnapshot &previous);
void discard_usage_request();
bool request_daily_apps(HWND destination, int slot, DWORD end_day, int days, unsigned request_id,
                        bool show_preview);
void cancel_history_request();
void discard_daily_apps_request();
