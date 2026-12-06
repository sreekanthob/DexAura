#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void daily_report_show(HWND anchor);
void daily_report_show_taskbar(HWND anchor);
void daily_report_close(void);
void daily_report_meter_changed(void);
void daily_report_usage_changed(void);

#ifdef __cplusplus
}
#endif
