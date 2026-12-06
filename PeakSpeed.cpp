#include "PeakSpeed.h"
#include "UsageData.h"

namespace {
constexpr wchar_t path[] = L"Software\\NetMeter";
constexpr wchar_t name[] = L"NetworkPeaks";
NetworkPeaks peaks;
bool loaded;
bool dirty;
ULONGLONG last_write;

void sync_day()
{
    if (!loaded) {
        DWORD size = sizeof(peaks);
        if (RegGetValueW(HKEY_CURRENT_USER, path, name, RRF_RT_REG_BINARY, nullptr,
                         &peaks, &size) != ERROR_SUCCESS || size != sizeof(peaks) || peaks.version != 1)
            peaks = {};
        loaded = true;
    }
    const auto day = usage_local_day();
    if (peaks.local_day != day) {
        peaks.local_day = day;
        peaks.version = 1;
        ZeroMemory(peaks.today, sizeof(peaks.today));
        dirty = true;
    }
}
}

void record_speed_peaks(double download, double upload)
{
    sync_day();
    const ULONGLONG rates[]{static_cast<ULONGLONG>(download), static_cast<ULONGLONG>(upload)};
    for (int i = 0; i < 2; ++i) {
        if (rates[i] <= peaks.today[i].rate)
            continue;
        peaks.today[i].rate = rates[i];
        GetSystemTimeAsFileTime(&peaks.today[i].time);
        if (rates[i] > peaks.all_time[i].rate)
            peaks.all_time[i] = peaks.today[i];
        dirty = true;
    }
    const auto now = GetTickCount64();
    if (dirty && (!last_write || now - last_write >= 5000)) {
        last_write = now;
        save_speed_peaks();
    }
}

NetworkPeaks network_peaks(void)
{
    sync_day();
    return peaks;
}

void save_speed_peaks(void)
{
    if (loaded && dirty)
        dirty = RegSetKeyValueW(HKEY_CURRENT_USER, path, name, REG_BINARY, &peaks, sizeof(peaks)) != ERROR_SUCCESS;
}
