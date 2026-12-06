#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
// MinGW declares BYTE and boolean as the same C++ template argument.
#define ____FIReference_1_BYTE_INTERFACE_DEFINED__
#include <windows.networking.connectivity.h>
#include <wrl/client.h>
#include <algorithm>
#include <unordered_map>
#include <vector>
#include "UsageData.h"

namespace {
using namespace ABI::Windows::Networking::Connectivity;
using namespace ABI::Windows::Foundation;
using ABI::Windows::Foundation::Collections::IVectorView;
using Microsoft::WRL::ComPtr;

using UsageVector = IVectorView<NetworkUsage *>;
using UsageOperation = IAsyncOperation<UsageVector *>;

struct AttributedUsage : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_BytesSent(UINT64 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_BytesReceived(UINT64 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AttributionId(HSTRING *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AttributionName(HSTRING *) = 0;
};
using AppVector = IVectorView<AttributedUsage *>;
using AppOperation = IAsyncOperation<AppVector *>;
struct ConnectionProfile3 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAttributedNetworkUsageAsync(DateTime, DateTime, NetworkUsageStates,
                                                                   AppOperation **) = 0;
};
constexpr IID profile3_id{0x578c2528, 0x4cd9, 0x4161, {0x80, 0x45, 0x20, 0x1c, 0xfd, 0x5b, 0x11, 0x5c}};
const NetworkUsageStates all_states{TriStates_DoNotCare, TriStates_DoNotCare};

struct WinString {
    HSTRING value = nullptr;
    ~WinString() { WindowsDeleteString(value); }
    std::wstring text() const {
        UINT32 length;
        auto characters = WindowsGetStringRawBuffer(value, &length);
        return std::wstring(characters, length);
    }
};

constexpr LONGLONG day_ticks = 864000000000;

struct Request {
    HWND window;
    DWORD day;
    bool show_preview;
    HANDLE stop;
    int days = 1;
    DWORD end_day = 0;
    unsigned request_id = 0;
};

struct Worker {
    HANDLE thread = nullptr;
    HANDLE stop = nullptr;
};
Worker usage_job, daily_apps_jobs[4], archive_job;
constexpr wchar_t archive_key[] = L"Software\\NetMeter\\NetworkDays";
ULONGLONG calendar_ticks(const SYSTEMTIME &date)
{
    FILETIME time{};
    SystemTimeToFileTime(&date, &time);
    return static_cast<ULONGLONG>(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}
SRWLOCK report_delivery = SRWLOCK_INIT;

DateTime as_datetime(FILETIME time)
{
    return { (static_cast<LONGLONG>(time.dwHighDateTime) << 32) | time.dwLowDateTime };
}

DateTime calendar_midnight(DWORD day, int offset = 0)
{
    const auto local = usage_calendar_date(day, offset);
    SYSTEMTIME utc{};
    FILETIME time{};
    if (TzSpecificLocalTimeToSystemTimeEx(nullptr, &local, &utc))
        SystemTimeToFileTime(&utc, &time);
    else
        SystemTimeToFileTime(&local, &time);
    return as_datetime(time);
}

template <typename Vector>
bool read_operation(IAsyncOperation<Vector *> *operation, ComPtr<Vector> &values,
                    HANDLE stop, ULONGLONG deadline)
{
    if (!operation)
        return false;
    ComPtr<IAsyncInfo> info;
    if (FAILED(operation->QueryInterface(IID_PPV_ARGS(&info))))
        return false;
    AsyncStatus status;
    while (SUCCEEDED(info->get_Status(&status))) {
        if (status == AsyncStatus::Completed)
            return SUCCEEDED(operation->GetResults(&values)) && values;
        if (status != AsyncStatus::Started)
            return false;
        if (GetTickCount64() >= deadline || WaitForSingleObject(stop, 40) == WAIT_OBJECT_0) {
            info->Cancel();
            return false;
        }
    }
    return false;
}

bool profile_enabled(IConnectionProfile *profile)
{
    ComPtr<INetworkAdapter> adapter;
    UINT32 type;
    if (FAILED(profile->get_NetworkAdapter(&adapter)) || !adapter ||
        FAILED(adapter->get_IanaInterfaceType(&type)))
        return true;
    return type != 24 && type != 131; // IANA software loopback and tunnel.
}

bool sum_usage(UsageOperation *operation, unsigned long long &sent,
               unsigned long long &received, HANDLE stop, ULONGLONG deadline,
               std::vector<DailyAppsSnapshot::Traffic> *timeline = nullptr)
{
    ComPtr<UsageVector> values;
    if (!read_operation(operation, values, stop, deadline))
        return false;
    UINT32 count;
    if (FAILED(values->get_Size(&count)))
        return false;
    if (timeline)
        timeline->resize(count);
    for (UINT32 index = 0; index < count; ++index) {
        ComPtr<INetworkUsage> item;
        UINT64 tx, rx;
        if (FAILED(values->GetAt(index, &item)) || !item ||
            FAILED(item->get_BytesSent(&tx)) || FAILED(item->get_BytesReceived(&rx)))
            return false;
        sent += tx;
        received += rx;
        if (timeline)
            (*timeline)[index] = {rx, tx};
    }
    return true;
}

void publish_snapshot(const Request &request, UsageSnapshot *snapshot)
{
    if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0 ||
        !PostMessageW(request.window, NETMETER_USAGE_READY, 0, reinterpret_cast<LPARAM>(snapshot)))
        delete snapshot;
}

bool connected_profiles(std::vector<ComPtr<IConnectionProfile>> &entries)
{
    const wchar_t runtime_name[] = L"Windows.Networking.Connectivity.NetworkInformation";
    HSTRING_HEADER header;
    HSTRING runtime;
    ComPtr<INetworkInformationStatics> network;
    ComPtr<IVectorView<ConnectionProfile *>> profiles;
    if (FAILED(WindowsCreateStringReference(runtime_name, ARRAYSIZE(runtime_name) - 1, &header, &runtime)) ||
        FAILED(RoGetActivationFactory(runtime, IID_PPV_ARGS(&network))) ||
        FAILED(network->GetConnectionProfiles(&profiles)) || !profiles)
        return false;

    UINT32 count;
    if (FAILED(profiles->get_Size(&count)))
        return false;
    entries.reserve(count);
    for (UINT32 index = 0; index < count; ++index) {
        ComPtr<IConnectionProfile> entry;
        if (FAILED(profiles->GetAt(index, &entry)) || !entry || !profile_enabled(entry.Get()))
            continue;
        NetworkConnectivityLevel level = NetworkConnectivityLevel_None;
        entry->GetNetworkConnectivityLevel(&level);
        if (level == NetworkConnectivityLevel_InternetAccess)
            entries.insert(entries.begin(), std::move(entry));
        else
            entries.push_back(std::move(entry));
    }
    return true;
}

void read_usage(const Request &request, UsageSnapshot &result)
{
    std::vector<ComPtr<IConnectionProfile>> entries;
    if (!connected_profiles(entries))
        return;
    FILETIME current_time;
    GetSystemTimeAsFileTime(&current_time);
    const auto now = as_datetime(current_time);
    const auto today = calendar_midnight(request.day);
    result.available = entries.empty();
    constexpr size_t batch_size = 8;
    for (size_t first = 0; first < entries.size(); first += batch_size) {
        if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0)
            return;
        const auto end = (std::min)(entries.size(), first + batch_size);
        const auto deadline = GetTickCount64() + 6000;
        ComPtr<UsageOperation> operations[batch_size];
        for (size_t i = first; i < end; ++i) {
            ComPtr<IConnectionProfile2> profile;
            if (SUCCEEDED(entries[i].As(&profile)))
                profile->GetNetworkUsageAsync(today, now, DataUsageGranularity_Total,
                                              all_states, &operations[i - first]);
        }
        for (size_t i = first; i < end; ++i) {
            ULONGLONG sent = 0, received = 0;
            if (!sum_usage(operations[i - first].Get(), sent, received, request.stop, deadline)) {
                result.partial = true;
                continue;
            }
            result.available = true;
            result.sent += sent;
            result.received += received;
            if (request.show_preview && i == 0 && entries.size() > 1) {
                auto *preview = new UsageSnapshot(result);
                preview->provisional = true;
                publish_snapshot(request, preview);
            }
        }
    }
}

DWORD WINAPI usage_worker(void *parameter)
{
    auto request = *static_cast<Request *>(parameter);
    delete static_cast<Request *>(parameter);
    auto *result = new UsageSnapshot;
    result->local_day = request.day;
    if (SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED))) {
        read_usage(request, *result);
        RoUninitialize();
    }
    publish_snapshot(request, result);
    CloseHandle(request.stop);
    return 0;
}

using AppTotals = std::unordered_map<std::wstring, AppUsage>;

bool read_app_totals(AppOperation *operation, AppTotals &totals, HANDLE stop, ULONGLONG deadline)
{
    ComPtr<AppVector> values;
    UINT32 count;
    if (!read_operation(operation, values, stop, deadline) || FAILED(values->get_Size(&count)))
        return false;
    bool complete = true;
    for (UINT32 index = 0; index < count; ++index) {
        ComPtr<AttributedUsage> entry;
        WinString identity, name;
        UINT64 received, sent;
        if (FAILED(values->GetAt(index, &entry)) || !entry ||
            FAILED(entry->get_AttributionId(&identity.value)) ||
            FAILED(entry->get_BytesReceived(&received)) || FAILED(entry->get_BytesSent(&sent))) {
            complete = false;
            continue;
        }
        if (!received && !sent)
            continue;
        entry->get_AttributionName(&name.value);
        auto app = describe_usage_attribution(identity.text(), name.text());
        if (!app.identity.empty()) {
            auto key = app_identity_key(app.identity);
            auto &total = totals.try_emplace(std::move(key), std::move(app)).first->second;
            total.received += received;
            total.sent += sent;
        }
    }
    return complete;
}

void publish_daily_apps(const Request &request, DailyAppsSnapshot *snapshot)
{
    AcquireSRWLockShared(&report_delivery);
    if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0 ||
        !PostMessageW(request.window, daily_apps_ready, 0, reinterpret_cast<LPARAM>(snapshot)))
        delete snapshot;
    ReleaseSRWLockShared(&report_delivery);
}

using Traffic = DailyAppsSnapshot::Traffic;

bool archived_traffic(DWORD day, Traffic &usage)
{
    wchar_t name[9];
    swprintf(name, ARRAYSIZE(name), L"%08u", static_cast<unsigned>(day));
    DWORD size = sizeof(usage);
    return RegGetValueW(HKEY_CURRENT_USER, archive_key, name, RRF_RT_REG_BINARY, nullptr,
                        &usage, &size) == ERROR_SUCCESS && size == sizeof(usage);
}

void save_archived_traffic(DWORD day, const Traffic &usage)
{
    wchar_t name[9];
    swprintf(name, ARRAYSIZE(name), L"%08u", static_cast<unsigned>(day));
    RegSetKeyValueW(HKEY_CURRENT_USER, archive_key, name, REG_BINARY, &usage, sizeof(usage));
}

struct DayTraffic {
    Traffic bytes;
    bool available = false;
    bool complete = false;
};

void add_traffic(Traffic &total, const Traffic &traffic)
{
    total.received += traffic.received;
    total.sent += traffic.sent;
}

void read_traffic(const Request &request, const std::vector<ComPtr<IConnectionProfile>> &entries,
                  DateTime start, DateTime end, DataUsageGranularity granularity,
                  DayTraffic *bins, size_t count, DayTraffic &total)
{
    if (end.UniversalTime <= start.UniversalTime || entries.empty())
        return;
    constexpr size_t batch_size = 8;
    unsigned chart_profiles = 0, total_profiles = 0;
    for (size_t first = 0; first < entries.size(); first += batch_size) {
        if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0)
            return;
        const size_t end_index = (std::min)(entries.size(), first + batch_size);
        ComPtr<IConnectionProfile2> profiles[batch_size];
        ComPtr<UsageOperation> operations[batch_size];
        const auto deadline = GetTickCount64() + 6500;
        for (size_t i = first; i < end_index; ++i) {
            const auto slot = i - first;
            if (SUCCEEDED(entries[i].As(&profiles[slot])))
                profiles[slot]->GetNetworkUsageAsync(start, end, granularity, all_states, &operations[slot]);
        }
        for (size_t i = first; i < end_index; ++i) {
            const auto slot = i - first;
            Traffic bytes;
            std::vector<Traffic> intervals;
            bool read = sum_usage(operations[slot].Get(), bytes.sent, bytes.received,
                                  request.stop, deadline, bins ? &intervals : nullptr);
            if (bins && read && intervals.size() == count) {
                ++chart_profiles;
                for (size_t k = 0; k < count; ++k)
                    add_traffic(bins[k].bytes, intervals[k]);
            } else if (bins && (!read || !intervals.empty())) {
                ComPtr<UsageOperation> fallback;
                bytes = {};
                read = profiles[slot] && WaitForSingleObject(request.stop, 0) != WAIT_OBJECT_0 &&
                       SUCCEEDED(profiles[slot]->GetNetworkUsageAsync(start, end, DataUsageGranularity_Total,
                                                                       all_states, &fallback)) &&
                       sum_usage(fallback.Get(), bytes.sent, bytes.received, request.stop, deadline);
            }
            if (bins && read && intervals.empty() && !bytes.received && !bytes.sent)
                ++chart_profiles;
            if (read) {
                ++total_profiles;
                add_traffic(total.bytes, bytes);
            }
        }
    }
    total.available = total_profiles != 0;
    total.complete = total_profiles == entries.size();
    for (size_t i = 0; bins && i < count; ++i) {
        bins[i].available = chart_profiles != 0;
        bins[i].complete = chart_profiles == entries.size();
    }
}

void read_day_traffic(const Request &request,
                      const std::vector<ComPtr<IConnectionProfile>> &entries,
                      DWORD end_day, int day_count, DateTime now,
                      std::vector<DayTraffic> &days, DayTraffic &total)
{
    const DWORD start_day = usage_day_number(usage_calendar_date(end_day, 1 - day_count));
    days.resize(day_count);
    for (int i = 0; i < day_count;) {
        if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0)
            return;
        const auto date = usage_day_number(usage_calendar_date(start_day, i));
        if (date < request.day && archived_traffic(date, days[i].bytes)) {
            days[i].available = days[i].complete = true;
            total.available = true;
            add_traffic(total.bytes, days[i++].bytes);
            continue;
        }
        auto start = calendar_midnight(start_day, i);
        if (usage_calendar_distance(request.day, date) > windows_usage_days || entries.empty()) {
            ++i;
            continue;
        }
        int length = 1;
        auto end = calendar_midnight(start_day, i + length);
        if (end.UniversalTime - start.UniversalTime == day_ticks) {
            for (; i + length < day_count; ++length) {
                const auto next_date = usage_day_number(usage_calendar_date(start_day, i + length));
                Traffic saved;
                if (next_date < request.day && archived_traffic(next_date, saved))
                    break;
                const auto next = calendar_midnight(start_day, i + length + 1);
                if (next.UniversalTime - end.UniversalTime != day_ticks)
                    break;
                end = next;
            }
        }
        end.UniversalTime = (std::min)(end.UniversalTime, now.UniversalTime);
        DayTraffic segment;
        if (length == 1) {
            read_traffic(request, entries, start, end, DataUsageGranularity_Total, nullptr, 0, segment);
            days[i] = segment;
        } else {
            read_traffic(request, entries, start, end, DataUsageGranularity_PerDay,
                         days.data() + i, length, segment);
        }
        const bool may_archive = segment.complete && WaitForSingleObject(request.stop, 0) != WAIT_OBJECT_0;
        for (int j = 0; may_archive && j < length; ++j) {
            const DWORD archive_day = usage_day_number(usage_calendar_date(start_day, i + j));
            if (days[i + j].complete && archive_day < request.day &&
                now.UniversalTime - calendar_midnight(archive_day, 1).UniversalTime >= 36000000000LL)
                save_archived_traffic(archive_day, days[i + j].bytes);
        }
        total.available |= segment.available;
        add_traffic(total.bytes, segment.bytes);
        i += length;
    }
    total.complete = std::all_of(days.begin(), days.end(), [](const auto &day) { return day.complete; });
}

void append_app_totals(const AppTotals &totals, DailyAppsSnapshot &result)
{
    result.apps.reserve(totals.size());
    for (const auto &record : totals)
        result.apps.push_back(record.second);
}

void read_daily_apps(const Request &request, DailyAppsSnapshot &result)
{
    std::vector<ComPtr<IConnectionProfile>> entries;
    const bool profiles_available = connected_profiles(entries);
    FILETIME current_time;
    GetSystemTimeAsFileTime(&current_time);
    const auto now = as_datetime(current_time);
    const DWORD first_day = usage_day_number(usage_calendar_date(request.end_day, 1 - request.days));
    const auto start = calendar_midnight(first_day);
    auto end = calendar_midnight(request.end_day, 1);
    end.UniversalTime = (std::min)(end.UniversalTime, now.UniversalTime);
    AppTotals totals;
    const auto publish_preview = [&] {
        auto *preview = new DailyAppsSnapshot(result);
        preview->provisional = true;
        // App attribution has its own delivery and completeness.
        publish_daily_apps(request, preview);
    };

    // Request attributed data before reading the chart so Windows can work on both in parallel.
    std::vector<ComPtr<AppOperation>> apps(entries.size());
    const auto attribution_first = usage_day_number(usage_calendar_date(request.day, -29));
    const auto app_start = calendar_midnight((std::max)(first_day, attribution_first));
    const bool has_attribution_window = app_start.UniversalTime < end.UniversalTime;
    unsigned app_profiles = 0;
    bool app_errors = false;
    const auto request_attribution = [&](size_t first, size_t last) {
        for (size_t i = first; i < last && has_attribution_window; ++i) {
            ComPtr<ConnectionProfile3> attributed;
            if (FAILED(entries[i]->QueryInterface(profile3_id,
                       reinterpret_cast<void **>(attributed.GetAddressOf()))) ||
                FAILED(attributed->GetAttributedNetworkUsageAsync(app_start, end, all_states, &apps[i])))
                app_errors = true;
        }
    };
    const auto priority = (std::min)(entries.size(), size_t{1});
    if (request.days != 1)
        request_attribution(0, priority);

    // Ready attribution can reach the app table before a slow chart query.
    if (request.show_preview) {
        for (auto &operation : apps) {
            ComPtr<IAsyncInfo> info;
            AsyncStatus status = AsyncStatus::Started;
            if (operation && SUCCEEDED(operation.As(&info)) &&
                SUCCEEDED(info->get_Status(&status)) && status == AsyncStatus::Completed) {
                const bool complete = read_app_totals(operation.Get(), totals, request.stop, GetTickCount64());
                app_errors |= !complete;
                app_profiles += complete;
                operation.Reset();
            }
        }
        if (!totals.empty()) {
            auto *preview = new DailyAppsSnapshot(result);
            preview->provisional = true;
            preview->apps_available = true;
            append_app_totals(totals, *preview);
            publish_daily_apps(request, preview);
        }
    }

    DayTraffic aggregate;
    if (request.days == 1 && usage_calendar_distance(request.day, request.end_day) <= windows_usage_days) {
        constexpr LONGLONG hour_ticks = day_ticks / 24;
        const auto count = static_cast<size_t>((std::max)(0LL,
            (end.UniversalTime - start.UniversalTime + hour_ticks - 1) / hour_ticks));
        std::vector<DayTraffic> hourly(count);
        const auto map_hours = [&](DailyAppsSnapshot &snapshot, const std::vector<DayTraffic> &data) {
            snapshot.timeline.assign(24, {});
            snapshot.recorded.assign(24, false);
            for (size_t i = 0; i < count; ++i) {
                ULARGE_INTEGER stamp{};
                stamp.QuadPart = static_cast<ULONGLONG>(start.UniversalTime + i * hour_ticks);
                const FILETIME file{stamp.LowPart, stamp.HighPart};
                SYSTEMTIME utc{}, local{};
                if (FileTimeToSystemTime(&file, &utc) && SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local)) {
                    add_traffic(snapshot.timeline[local.wHour], data[i].bytes);
                    snapshot.recorded[local.wHour] = snapshot.recorded[local.wHour] || data[i].available;
                }
            }
            snapshot.chart_partial = std::any_of(data.begin(), data.end(), [](const auto &bin) { return !bin.complete; });
        };
        if (!entries.empty()) {
            // The connected profile usually owns the current data. Read its hour
            // buckets before queueing unrelated saved networks with the same broker.
            const std::vector<ComPtr<IConnectionProfile>> connected{entries.front()};
            read_traffic(request, connected, start, end, DataUsageGranularity_PerHour, hourly.data(), count, aggregate);
            if (request.show_preview && aggregate.available &&
                std::any_of(hourly.begin(), hourly.end(), [](const auto &bin) { return bin.available; })) {
                auto *preview = new DailyAppsSnapshot(result);
                preview->available = preview->provisional = true;
                preview->partial = entries.size() > 1 || !aggregate.complete;
                preview->total = aggregate.bytes;
                map_hours(*preview, hourly);
                preview->chart_partial |= entries.size() > 1;
                publish_daily_apps(request, preview);
            }
            request_attribution(0, priority);
            if (entries.size() > 1) {
                const std::vector<ComPtr<IConnectionProfile>> saved(entries.begin() + 1, entries.end());
                std::vector<DayTraffic> extra_hours(count);
                DayTraffic extra;
                read_traffic(request, saved, start, end, DataUsageGranularity_PerHour, extra_hours.data(), count, extra);
                add_traffic(aggregate.bytes, extra.bytes);
                aggregate.available |= extra.available;
                aggregate.complete &= extra.complete;
                for (size_t i = 0; i < count; ++i) {
                    add_traffic(hourly[i].bytes, extra_hours[i].bytes);
                    hourly[i].available |= extra_hours[i].available;
                    hourly[i].complete &= extra_hours[i].complete;
                }
            }
        }
        map_hours(result, hourly);
    }
    if (request.days == 1 && result.timeline.empty())
        request_attribution(0, priority);
    if (request.days != 1 || !aggregate.available) {
        std::vector<DayTraffic> days;
        DayTraffic daily;
        read_day_traffic(request, entries, request.end_day, request.days, now, days, daily);
        if (daily.available && (!aggregate.available || daily.complete))
            aggregate = daily;
        if (request.days != 1) {
            result.days_per_bin = (request.days + 29) / 30;
            result.timeline.resize((request.days + result.days_per_bin - 1) / result.days_per_bin);
            result.recorded.resize(result.timeline.size());
            for (int i = 0; i < request.days; ++i) {
                add_traffic(result.timeline[i / result.days_per_bin], days[i].bytes);
                result.recorded[i / result.days_per_bin] = result.recorded[i / result.days_per_bin] || days[i].available;
            }
            result.chart_partial = !daily.complete;
        }
    }
    if (request.days == 1 && aggregate.available &&
        std::none_of(result.recorded.begin(), result.recorded.end(), [](bool value) { return value; }))
        result.chart_partial = true;
    result.total = aggregate.bytes;
    result.available = aggregate.available;
    result.partial = !aggregate.complete;
    if (request.show_preview && result.available)
        publish_preview();

    constexpr size_t attribution_batch_size = 8;
    const auto deadline = GetTickCount64() + 8000;
    for (size_t first = 0; first < apps.size() && has_attribution_window; first += attribution_batch_size) {
        if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0)
            return;
        const size_t last = (std::min)(apps.size(), first + attribution_batch_size);
        request_attribution((std::max)(priority, first), last);
        for (size_t i = first; i < last; ++i) {
            if (!apps[i])
                continue;
            const bool complete = read_app_totals(apps[i].Get(), totals, request.stop, deadline);
            app_errors |= !complete;
            app_profiles += complete;
        }
    }
    result.apps_available = !totals.empty() || app_profiles ||
        (profiles_available && has_attribution_window && entries.empty());
    result.apps_partial = app_errors || !result.apps_available || first_day < attribution_first;
    append_app_totals(totals, result);
    if (!result.apps.empty())
        result.parents = std::make_shared<const AppParents>(discover_app_parents());
}

DWORD WINAPI archive_worker(void *parameter)
{
    std::unique_ptr<Request> request(static_cast<Request *>(parameter));
    if (SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED))) {
        std::vector<ComPtr<IConnectionProfile>> entries;
        if (connected_profiles(entries)) {
            FILETIME time;
            GetSystemTimeAsFileTime(&time);
            std::vector<DayTraffic> days;
            DayTraffic total;
            read_day_traffic(*request, entries, request->end_day, windows_usage_days,
                             as_datetime(time), days, total);
        }
        RoUninitialize();
    }
    CloseHandle(request->stop);
    return 0;
}

void publish_archived_preview(const Request &request, const DailyAppsSnapshot &snapshot)
{
    if (!request.show_preview || request.end_day >= request.day)
        return;
    auto preview = std::make_unique<DailyAppsSnapshot>(snapshot);
    preview->days_per_bin = (request.days + 29) / 30;
    if (request.days > 1) {
        const auto bins = (request.days + preview->days_per_bin - 1) / preview->days_per_bin;
        preview->timeline.resize(bins);
        preview->recorded.resize(bins);
    }
    const auto first = usage_day_number(usage_calendar_date(request.end_day, 1 - request.days));
    int recorded_days = 0;
    for (int i = 0; i < request.days; ++i) {
        if (WaitForSingleObject(request.stop, 0) == WAIT_OBJECT_0)
            return;
        const auto date = usage_day_number(usage_calendar_date(first, i));
        if (date >= request.day)
            break;
        Traffic traffic;
        if (!archived_traffic(date, traffic))
            continue;
        ++recorded_days;
        add_traffic(preview->total, traffic);
        if (!preview->timeline.empty()) {
            const auto bin = i / preview->days_per_bin;
            add_traffic(preview->timeline[bin], traffic);
            preview->recorded[bin] = true;
        }
    }
    if (recorded_days) {
        preview->available = preview->provisional = true;
        preview->partial = recorded_days != request.days;
        preview->chart_partial = request.days == 1 || recorded_days != request.days;
        publish_daily_apps(request, preview.release());
    }
}

DWORD WINAPI daily_apps_worker(void *parameter)
{
    auto request = *static_cast<Request *>(parameter);
    delete static_cast<Request *>(parameter);
    auto *result = new DailyAppsSnapshot;
    result->local_day = request.day;
    result->days = request.days;
    result->end_day = request.end_day;
    result->request_id = request.request_id;
    publish_archived_preview(request, *result);
    if (SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED))) {
        read_daily_apps(request, *result);
        RoUninitialize();
    }
    publish_daily_apps(request, result);
    CloseHandle(request.stop);
    return 0;
}

void release_worker(Worker &worker)
{
    if (worker.thread) {
        CloseHandle(worker.thread);
        CloseHandle(worker.stop);
        worker = {};
    }
}

bool start_worker(Worker &worker, Request request, LPTHREAD_START_ROUTINE run)
{
    if (worker.thread && WaitForSingleObject(worker.thread, 0) != WAIT_OBJECT_0)
        return false;
    release_worker(worker);
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event)
        return false;
    if (!DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &request.stop,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(event);
        return false;
    }
    auto *parameter = new Request(request);
    HANDLE thread = CreateThread(nullptr, 0, run, parameter, 0, nullptr);
    if (!thread) {
        delete parameter;
        CloseHandle(request.stop);
        CloseHandle(event);
        return false;
    }
    worker = {thread, event};
    return true;
}

void stop_worker(Worker &worker, DWORD wait_ms)
{
    if (worker.thread) {
        SetEvent(worker.stop);
        if (wait_ms)
            WaitForSingleObject(worker.thread, wait_ms);
        release_worker(worker);
    }
}
} // namespace

DWORD usage_local_day()
{
    SYSTEMTIME today;
    GetLocalTime(&today);
    return usage_day_number(today);
}

DWORD usage_day_number(const SYSTEMTIME &date)
{
    return date.wYear * 10000 + date.wMonth * 100 + date.wDay;
}

SYSTEMTIME usage_calendar_date(DWORD day, int offset)
{
    SYSTEMTIME date{};
    date.wYear = static_cast<WORD>(day / 10000);
    date.wMonth = static_cast<WORD>((day / 100) % 100);
    date.wDay = static_cast<WORD>(day % 100);
    const auto ticks = static_cast<LONGLONG>(calendar_ticks(date)) + offset * day_ticks;
    if (ticks > 0) {
        const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
        FileTimeToSystemTime(&time, &date);
    }
    return date;
}

int usage_calendar_distance(DWORD newer, DWORD older)
{
    const auto first = static_cast<LONGLONG>(calendar_ticks(usage_calendar_date(newer)));
    const auto last = static_cast<LONGLONG>(calendar_ticks(usage_calendar_date(older)));
    return static_cast<int>((first - last) / day_ticks);
}

DWORD oldest_network_usage_day()
{
    const auto today = usage_local_day();
    DWORD oldest = usage_day_number(usage_calendar_date(today, -windows_usage_days));
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, archive_key, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return oldest;
    for (DWORD i = 0;; ++i) {
        wchar_t name[32]{};
        DWORD size = ARRAYSIZE(name);
        const auto status = RegEnumValueW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        if (status == ERROR_SUCCESS && size == 8 && wcsspn(name, L"0123456789") == 8)
            oldest = (std::min)(oldest, static_cast<DWORD>(wcstoul(name, nullptr, 10)));
    }
    RegCloseKey(key);
    return oldest;
}

void request_usage_archive()
{
    static DWORD attempted_day = 0;
    SYSTEMTIME local{};
    GetLocalTime(&local);
    const auto today = usage_day_number(local);
    if (today != attempted_day && local.wHour >= 1 &&
        start_worker(archive_job, {nullptr, today, false, nullptr, windows_usage_days,
            usage_day_number(usage_calendar_date(today, -1))}, archive_worker))
        attempted_day = today;
}

bool request_usage(HWND destination, const UsageSnapshot &previous)
{
    const auto day = usage_local_day();
    return start_worker(usage_job, {destination, day, !previous.available, nullptr}, usage_worker);
}

void discard_usage_request()
{
    stop_worker(usage_job, 250);
    stop_worker(archive_job, 0);
}

bool request_daily_apps(HWND destination, int slot, DWORD end_day, int days, unsigned request_id,
                        bool show_preview)
{
    return start_worker(daily_apps_jobs[slot], {destination, usage_local_day(), show_preview,
                                               nullptr, days, end_day, request_id}, daily_apps_worker);
}

void cancel_history_request()
{
    AcquireSRWLockExclusive(&report_delivery);
    stop_worker(daily_apps_jobs[3], 0);
    ReleaseSRWLockExclusive(&report_delivery);
}

void discard_daily_apps_request()
{
    AcquireSRWLockExclusive(&report_delivery);
    for (auto &worker : daily_apps_jobs)
        stop_worker(worker, 0);
    ReleaseSRWLockExclusive(&report_delivery);
}
