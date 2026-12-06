#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include "DesktopGlass.h"

namespace {
constexpr DWORD exclude_from_capture = 0x11;
constexpr size_t optical_pixel_budget = 235000;

struct Sample {
    RECT area{};
    UINT dpi = 96;
    LiquidGlassConfig config;
};

bool capture(const Sample &sample, DesktopGlassFrame &frame)
{
    const int screen_width = sample.area.right - sample.area.left;
    const int screen_height = sample.area.bottom - sample.area.top;
    const double area = static_cast<double>(screen_width) * screen_height;
    const double scale = (std::min)(1.0, std::sqrt(optical_pixel_budget / area));
    frame.width = (std::max)(1, static_cast<int>(screen_width * scale));
    frame.height = (std::max)(1, static_cast<int>(screen_height * scale));
    const auto screen = GetDC(nullptr);
    if (!screen)
        return false;
    const auto dc = CreateCompatibleDC(screen);
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), frame.width, -frame.height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void *pixels = nullptr;
    const auto bitmap = dc ? CreateDIBSection(dc, &format, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    bool ok = false;
    if (bitmap) {
        const auto previous = SelectObject(dc, bitmap);
        SetStretchBltMode(dc, HALFTONE);
        ok = StretchBlt(dc, 0, 0, frame.width, frame.height, screen, sample.area.left, sample.area.top,
                        screen_width, screen_height, SRCCOPY) != FALSE;
        if (ok) {
            GdiFlush();
            const auto *source = static_cast<const DWORD *>(pixels);
            frame.pixels.assign(source, source + static_cast<size_t>(frame.width) * frame.height);
        }
        SelectObject(dc, previous);
        DeleteObject(bitmap);
    }
    if (dc)
        DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}
}

struct DesktopGlass::State {
    HWND target;
    bool active = false;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    bool stop = false, pending = false;
    Sample sample;
    DesktopGlassFrame ready;

    explicit State(HWND window) : target(window) {}

    void run()
    {
        DesktopGlassFrame previous, incoming, output;
        LiquidGlassConfig previous_config{};
        UINT previous_dpi = 0;
        for (;;) {
            Sample next;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return stop || pending; });
                if (stop)
                    return;
                next = sample;
                pending = false;
            }
            if (!capture(next, incoming))
                continue;
            if (std::all_of(incoming.pixels.begin(), incoming.pixels.end(),
                            [](DWORD pixel) { return (pixel & 0x00ffffff) == 0; }))
                continue;
            for (auto &pixel : incoming.pixels)
                pixel |= 0xff000000;
            const UINT sample_dpi = (std::max)(1, MulDiv(next.dpi, incoming.width, next.area.right - next.area.left));
            if (sample_dpi == previous_dpi && next.config.radius == previous_config.radius &&
                incoming.width == previous.width && incoming.height == previous.height && incoming.pixels == previous.pixels)
                continue;
            output.width = incoming.width;
            output.height = incoming.height;
            output.pixels = incoming.pixels;
            const RECT bounds{0, 0, output.width, output.height};
            apply_liquid_glass_pixels(incoming.pixels.data(), incoming.width, incoming.height,
                output.pixels.data(), output.width, output.height, bounds, sample_dpi, next.config);
            std::swap(previous, incoming);
            previous_config = next.config;
            previous_dpi = sample_dpi;
            std::lock_guard lock(mutex);
            if (!stop) {
                const bool notify = ready.pixels.empty();
                std::swap(ready, output);
                if (notify)
                    PostMessageW(target, desktop_glass_ready, 0, 0);
            }
        }
    }
};

DesktopGlass::DesktopGlass(HWND target) : state(std::make_unique<State>(target))
{
    // WDA_EXCLUDEFROMCAPTURE exposes the windows behind the report to desktop capture
    // without hiding the report on the physical display or allowing recursive feedback.
    DWORD affinity = 0;
    if (!SetWindowDisplayAffinity(target, exclude_from_capture) ||
        !GetWindowDisplayAffinity(target, &affinity) || affinity != exclude_from_capture) {
        SetWindowDisplayAffinity(target, WDA_NONE);
        return;
    }
    try {
        state->worker = std::thread([context = state.get()] { context->run(); });
        state->active = true;
    } catch (...) {
        SetWindowDisplayAffinity(target, WDA_NONE);
    }
}

DesktopGlass::~DesktopGlass()
{
    if (!state->active)
        return;
    {
        std::lock_guard lock(state->mutex);
        state->stop = true;
    }
    state->wake.notify_one();
    state->worker.join();
    SetWindowDisplayAffinity(state->target, WDA_NONE);
}

bool DesktopGlass::live() const
{
    return state->active;
}

void DesktopGlass::request(const RECT &area, UINT dpi, const LiquidGlassConfig &config)
{
    if (!state->active || area.right <= area.left || area.bottom <= area.top)
        return;
    {
        std::lock_guard lock(state->mutex);
        state->sample = {area, dpi, config};
        state->pending = true;
    }
    state->wake.notify_one();
}

bool DesktopGlass::take(DesktopGlassFrame &frame)
{
    std::lock_guard lock(state->mutex);
    if (state->ready.pixels.empty())
        return false;
    std::swap(frame, state->ready);
    state->ready.pixels.clear();
    return true;
}
