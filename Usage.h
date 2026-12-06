#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NETMETER_USAGE_READY (WM_APP + 2)
void usage_prime(HWND overlay);
void usage_sample(HWND overlay, ULONGLONG received, ULONGLONG sent);
void usage_accept(LPARAM result);
void usage_hover(HWND overlay);
void usage_show(HWND overlay);
void usage_dismiss(void);
void usage_close(HWND overlay);
void usage_persist_today(void);
ULONGLONG usage_current_limit(void);
void usage_limit_changed(void);
void usage_theme_changed(void);
void usage_set_hotspot(BOOL active, ULONGLONG received, ULONGLONG sent);

#ifdef __cplusplus
}
#endif
