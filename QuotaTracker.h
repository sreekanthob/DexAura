#pragma once
#include "QuotaFirewall.h"
#include "LiveProtocol.h"
#include <algorithm>
#include <vector>

class QuotaTracker {
public:
    explicit QuotaTracker(const wchar_t *user) : sid(user), previous(read_quota_traffic()) {}

    bool running() const { return !entries.empty(); }

    void sync()
    {
        const auto settings = read_app_quotas();
        const auto today = quota_day();
        if (memcmp(&settings, &configuration, sizeof(settings)) == 0 && day == today) {
            apply();
            return;
        }
        configuration = settings;
        if (day != today) {
            day = today;
            for (auto &entry : entries) {
                entry.traffic.sent = entry.traffic.received = 0;
                entry.traffic.initial_received = entry.traffic.initial_sent = 0;
                entry.retry_at = 0;
            }
        }
        for (auto &entry : entries)
            entry.config.limit = 0;
        for (DWORD i = 0; i < configuration.count; ++i) {
            const auto &next = configuration.entries[i];
            AppUsage app;
            app.identity = next.identity;
            app.package = next.package != FALSE;
            if (!app_quota_supported(app))
                continue;
            auto *entry = find(next.identity);
            if (!entry) {
                entries.emplace_back();
                entry = &entries.back();
                if (const auto *saved = find_quota_usage(previous, next.identity); saved && previous.day == day) {
                    entry->traffic = *saved;
                    entry->traffic.blocked = FALSE;
                } else {
                    wcscpy(entry->traffic.identity, next.identity);
                    if (next.initial_day == day) {
                        entry->traffic.initial_received = next.initial_received;
                        entry->traffic.initial_sent = next.initial_sent;
                    }
                }
            }
            entry->config = next;
            entry->retry_at = 0;
        }
        dirty = true;
        apply();
        previous = {};
    }

    void sample(const LiveFrame &frame)
    {
        if (!running())
            return;
        for (DWORD i = 0; i < frame.count; ++i) {
            const auto &process = frame.processes[i];
            const auto app = describe_process(process.pid);
            if (auto *entry = find(app.identity.c_str()); entry && entry->config.limit) {
                entry->traffic.received += process.received;
                entry->traffic.sent += process.sent;
                dirty = true;
            }
        }
        apply();
    }

private:
    struct Entry {
        AppQuota config{};
        QuotaUsage traffic{};
        UINT64 filters[4]{};
        ULONGLONG retry_at = 0;
    };
    const wchar_t *sid;
    QuotaTraffic previous;
    DWORD day = 0;
    QuotaSettings configuration;
    std::vector<Entry> entries;
    QuotaFirewall firewall;
    bool dirty = false;
    ULONGLONG last_write = 0;

    Entry *find(const wchar_t *identity)
    {
        for (auto &entry : entries)
            if (!_wcsicmp(entry.traffic.identity, identity))
                return &entry;
        return nullptr;
    }

    void apply()
    {
        const auto now = GetTickCount64();
        for (auto &entry : entries) {
            auto &data = entry.traffic;
            const auto &app = entry.config;
            const bool block = app.limit && app.allowed_day != day &&
                data.received + data.sent + data.initial_received + data.initial_sent >= app.limit;
            if (block != (data.blocked != FALSE) && now >= entry.retry_at) {
                data.error = firewall.update(sid, app, block, entry.filters);
                if (!data.error)
                    data.blocked = block ? TRUE : FALSE;
                entry.retry_at = data.error ? now + 5000 : 0;
                dirty = true;
            } else if (!block && !data.blocked && data.error) {
                data.error = 0;
                dirty = true;
            }
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(), [](const Entry &entry) {
            return !entry.config.limit && !entry.traffic.blocked;
        }), entries.end());
        if (!dirty || (last_write && now - last_write < 1000))
            return;
        QuotaTraffic traffic{};
        traffic.day = day;
        for (const auto &entry : entries) {
            if (traffic.count >= quota_slots)
                break;
            traffic.entries[traffic.count++] = entry.traffic;
        }
        last_write = now;
        dirty = RegSetKeyValueW(HKEY_CURRENT_USER, quota_key, quota_traffic, REG_BINARY,
                                 &traffic, sizeof(traffic)) != ERROR_SUCCESS;
    }
};
