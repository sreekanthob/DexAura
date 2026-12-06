#pragma once
#include <windows.h>

constexpr wchar_t collector_exe[] = L"NetMeterCollector.exe";
constexpr wchar_t collector_installed[] = L"NetMeterCollector2.exe";
constexpr wchar_t demand_name[] = L"Local\\NetMeter.LiveDemand.v2";
constexpr wchar_t mapping_name[] = L"Local\\NetMeter.LiveRates.v2";
constexpr wchar_t legacy_demand[] = L"Local\\NetMeter.LiveDemand.v1";
constexpr wchar_t legacy_mapping[] = L"Local\\NetMeter.LiveRates.v1";
constexpr DWORD live_protocol = 1;
constexpr DWORD live_slots = 2048;

enum class LiveState : DWORD { idle, starting, running, failed };

struct LiveProcess {
    DWORD pid;
    ULONGLONG received;
    ULONGLONG sent;
};

struct LiveFrame {
    volatile LONG sequence;
    DWORD version;
    LiveState state;
    DWORD error;
    DWORD sample_ms;
    DWORD count;
    ULONGLONG published;
    LiveProcess processes[live_slots];
};
