#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <new>
#include <vector>
#include "TaskbarLayout.h"

namespace {
using Microsoft::WRL::ComPtr;
constexpr LONG preferred_width = 132;
constexpr LONG compact_width = 88;
constexpr ULONGLONG refresh_ms = 3500;
constexpr ULONGLONG unavailable_retry_ms = 1500;

struct Interval { LONG left, right; };
struct Query {
    HWND notify{}, bar{};
    RECT bounds{};
    UINT dpi{};
    unsigned revision{};
};
struct Layout {
    bool valid = false;
    LONG desktop_end = 0;
    std::vector<Interval> occupied;
};

struct LayoutWorker {
    std::mutex mutex;
    std::condition_variable wake;
    HANDLE thread = nullptr;
    Query request;
    unsigned published = 0;
    ULONGLONG attempted_at = 0, sampled_at = 0;
    bool retry = false;
    Layout latest;
    bool stopping = false;
};
LayoutWorker *worker;

bool visible_interval(const RECT &item, const RECT &bar, Interval &span)
{
    RECT intersection{};
    if (!IntersectRect(&intersection, &item, &bar))
        return false;
    span = {intersection.left, intersection.right};
    return true;
}

bool read_class(IUIAutomationElement &item, const wchar_t *prefix)
{
    BSTR value = nullptr;
    item.get_CachedClassName(&value);
    const bool same = value && wcsncmp(value, prefix, wcslen(prefix)) == 0;
    SysFreeString(value);
    return same;
}

bool is_start_button(IUIAutomationElement &item)
{
    BSTR id = nullptr;
    item.get_CachedAutomationId(&id);
    const bool start = id && (!wcscmp(id, L"StartButton") || !wcscmp(id, L"Start"));
    SysFreeString(id);
    return start;
}

bool clickable(CONTROLTYPEID type)
{
    switch (type) {
    case UIA_ButtonControlTypeId:
    case UIA_CheckBoxControlTypeId:
    case UIA_ComboBoxControlTypeId:
    case UIA_EditControlTypeId:
    case UIA_HyperlinkControlTypeId:
    case UIA_ListItemControlTypeId:
    case UIA_MenuItemControlTypeId:
    case UIA_RadioButtonControlTypeId:
    case UIA_SplitButtonControlTypeId:
    case UIA_TabItemControlTypeId:
        return true;
    default:
        return false;
    }
}

Layout read_layout(IUIAutomation &ui, IUIAutomationCondition *all, IUIAutomationCacheRequest *cache,
                   const Query &query)
{
    Layout result;
    result.desktop_end = query.bounds.right;
    ComPtr<IUIAutomationElement> bar;
    ComPtr<IUIAutomationElementArray> elements;
    if (FAILED(ui.ElementFromHandle(query.bar, &bar)) ||
        FAILED(bar->FindAllBuildCache(TreeScope_Descendants, all, cache, &elements)) || !elements)
        return result;

    int length = 0;
    if (FAILED(elements->get_Length(&length)))
        return result;
    bool has_start = false, has_tray = false;
    const LONG margin = MulDiv(5, static_cast<int>(query.dpi), 96);
    for (int i = 0; i < length; ++i) {
        ComPtr<IUIAutomationElement> item;
        if (FAILED(elements->GetElement(i, &item)))
            continue;
        BOOL offscreen = TRUE;
        RECT bounds{};
        Interval span{};
        CONTROLTYPEID type{};
        if (FAILED(item->get_CachedIsOffscreen(&offscreen)) || offscreen ||
            FAILED(item->get_CachedBoundingRectangle(&bounds)) ||
            !visible_interval(bounds, query.bounds, span) ||
            FAILED(item->get_CachedControlType(&type)))
            continue;
        if (read_class(*item.Get(), L"TrayNotifyWnd") || read_class(*item.Get(), L"SystemTray.")) {
            has_tray = true;
            result.desktop_end = (std::min)(result.desktop_end, (std::max)(query.bounds.left, span.left - margin));
        } else if (clickable(type)) {
            has_start |= is_start_button(*item.Get()) || read_class(*item.Get(), L"Start");
            result.occupied.push_back({span.left - margin, span.right + margin});
        }
    }

    if (!has_start) {
        HWND start = FindWindowExW(query.bar, nullptr, L"Start", nullptr);
        RECT bounds{};
        Interval span{};
        if (start && GetWindowRect(start, &bounds) && visible_interval(bounds, query.bounds, span)) {
            result.occupied.push_back({span.left - margin, span.right + margin});
            has_start = true;
        }
    }

    if (!has_tray) {
        HWND tray = FindWindowExW(query.bar, nullptr, L"TrayNotifyWnd", nullptr);
        RECT bounds{};
        Interval span{};
        if (tray && GetWindowRect(tray, &bounds) && visible_interval(bounds, query.bounds, span)) {
            result.desktop_end = (std::max)(query.bounds.left, span.left - margin);
            has_tray = true;
        }
    }
    // Explorer can expose the tray before the Start button and app list are ready.
    result.valid = has_start && has_tray && result.desktop_end > query.bounds.left;
    if (result.valid)
        std::sort(result.occupied.begin(), result.occupied.end(),
                  [](const auto &a, const auto &b) { return a.left < b.left; });
    return result;
}

bool select_slot(const Layout &layout, LONG start, LONG ideal, LONG minimum, bool before_tray,
                 TaskbarMeterSlot &slot)
{
    bool found = false;
    const auto consider = [&](LONG left, LONG right) {
        const LONG width = (std::min)(ideal, right - left);
        if (width < minimum || (found && !before_tray))
            return;
        slot = {before_tray ? right - width : left, width};
        found = true;
    };
    LONG next = start;
    for (const auto &item : layout.occupied) {
        if (next >= layout.desktop_end || item.left >= layout.desktop_end)
            break;
        consider(next, item.left);
        next = (std::max)(next, item.right);
    }
    consider(next, layout.desktop_end);
    return found;
}

DWORD WINAPI run_probe(void *context)
{
    auto &work = *static_cast<LayoutWorker *>(context);
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        ComPtr<IUIAutomation> ui;
        ComPtr<IUIAutomationCondition> all;
        ComPtr<IUIAutomationCacheRequest> cache;
        if (SUCCEEDED(com) &&
            SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ui))) &&
            SUCCEEDED(ui->CreateTrueCondition(&all)) && SUCCEEDED(ui->CreateCacheRequest(&cache))) {
            constexpr PROPERTYID properties[]{UIA_AutomationIdPropertyId, UIA_ClassNamePropertyId,
                UIA_BoundingRectanglePropertyId, UIA_ControlTypePropertyId, UIA_IsOffscreenPropertyId};
            for (const auto property : properties)
                cache->AddProperty(property);
            cache->put_AutomationElementMode(AutomationElementMode_None);
        }
        unsigned revision = 0;
        for (;;) {
            Query query;
            {
                std::unique_lock lock(work.mutex);
                work.wake.wait(lock, [&] { return work.stopping || work.request.revision != revision; });
                if (work.stopping)
                    break;
                query = work.request;
                revision = query.revision;
            }

            auto result = cache ? read_layout(*ui.Get(), all.Get(), cache.Get(), query) : Layout{};
            std::lock_guard lock(work.mutex);
            if (work.stopping)
                break;
            if (work.request.revision == revision && work.request.bar == query.bar) {
                work.published = revision;
                work.attempted_at = GetTickCount64();
                work.retry = !result.valid;
                if (result.valid) {
                    work.latest = std::move(result);
                    work.sampled_at = work.attempted_at;
                    PostMessageW(query.notify, NETMETER_TASKBAR_LAYOUT_READY, 0, 0);
                }
            }
        }
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return 0;
}

bool start_probe()
{
    if (worker)
        return true;
    auto *created = new (std::nothrow) LayoutWorker;
    if (!created)
        return false;
    created->thread = CreateThread(nullptr, 0, run_probe, created, 0, nullptr);
    if (!created->thread) {
        delete created;
        return false;
    }
    worker = created;
    return true;
}
} // namespace

BOOL taskbar_meter_slot(HWND notify, HWND taskbar, const RECT *visible, UINT dpi,
                        BOOL before_tray, TaskbarMeterSlot *slot)
{
    if (!start_probe())
        return FALSE;
    std::lock_guard lock(worker->mutex);
    const auto &last = worker->request;
    const auto now = GetTickCount64();
    const auto refresh = worker->retry ? unavailable_retry_ms : refresh_ms;
    const bool changed = last.bar != taskbar || last.dpi != dpi || !EqualRect(&last.bounds, visible);
    if (changed || (last.revision == worker->published && now - worker->attempted_at >= refresh)) {
        if (changed)
            worker->latest = {};
        worker->request = {notify, taskbar, *visible, dpi, last.revision + 1};
        worker->wake.notify_one();
    }
    if (!worker->latest.valid || now - worker->sampled_at > 2 * refresh_ms)
        return FALSE;
    return select_slot(worker->latest, visible->left, MulDiv(preferred_width, dpi, 96),
                       MulDiv(compact_width, dpi, 96), before_tray != FALSE, *slot);
}

void taskbar_meter_layout_changed()
{
    if (!worker)
        return;
    std::lock_guard lock(worker->mutex);
    worker->request.bar = nullptr;
    worker->latest = {};
}

void stop_taskbar_meter_layout()
{
    if (!worker)
        return;
    {
        std::lock_guard lock(worker->mutex);
        worker->stopping = true;
        worker->wake.notify_one();
    }
    const bool stopped = WaitForSingleObject(worker->thread, 250) == WAIT_OBJECT_0;
    CloseHandle(worker->thread);
    if (stopped)
        delete worker;
    // UI Automation may still be waiting for Explorer when the process exits.
    worker = nullptr;
}
