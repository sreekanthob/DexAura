#pragma once
#include <windows.h>

typedef struct {
    ULONGLONG rate;
    FILETIME time;
} NetworkPeak;

typedef struct {
    DWORD local_day;
    DWORD version;
    NetworkPeak today[2], all_time[2]; // Download, upload.
} NetworkPeaks;

#ifdef __cplusplus
extern "C" {
#endif
void record_speed_peaks(double download, double upload);
NetworkPeaks network_peaks(void);
void save_speed_peaks(void);
#ifdef __cplusplus
}
#endif
