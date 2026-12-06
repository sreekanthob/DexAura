#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NETMETER_TASKBAR_LAYOUT_READY (WM_APP + 21)

typedef struct {
    LONG left;
    LONG width;
} TaskbarMeterSlot;

BOOL taskbar_meter_slot(HWND notify, HWND taskbar, const RECT *visible, UINT dpi,
                        BOOL before_tray, TaskbarMeterSlot *slot);
void taskbar_meter_layout_changed(void);
void stop_taskbar_meter_layout(void);

#ifdef __cplusplus
}
#endif
