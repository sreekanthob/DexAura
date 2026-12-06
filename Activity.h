#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void activity_start(HWND window);
void activity_tick(void);
void activity_power(WPARAM event, LPARAM data);
void activity_session(WPARAM event);
void activity_save(void);
void activity_stop(void);

#ifdef __cplusplus
}

#include <vector>
#include <array>
#include "LiveApps.h"

struct AppTime {
    AppUsage app;
    ULONGLONG ticks = 0;
};

struct DayActivity {
    ULONGLONG screen = 0;
    std::array<ULONGLONG, 24> measured{};
    std::array<ULONGLONG, 24> estimated{};
    bool tracked = false;
    bool has_estimate = false;
    std::vector<AppTime> apps;
};

DayActivity activity_day(DWORD day);
std::vector<DWORD> activity_recorded_days();
ULONGLONG activity_screen_seconds(bool *estimated = nullptr);
std::wstring format_activity_time(ULONGLONG seconds);
#endif
