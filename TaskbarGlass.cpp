#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <vector>
#include <memory>
#include "LiquidGlass.h"
#include "TaskbarGlass.h"

namespace {
constexpr wchar_t glass_class[] = L"NetMeter.TaskbarGlass";
constexpr UINT glass_sample_ms = 100;

struct Band {
    HWND bar{};
    HWND window{};
    RECT bounds{};
    unsigned rgb{}, alpha{};
    bool dirty = true;
    std::vector<DWORD> source, previous, optical;
    ~Band() { if (window) DestroyWindow(window); }
};
std::vector<std::unique_ptr<Band>> bands;

struct Bitmap {
    HDC dc{};
    HBITMAP image{};
    HGDIOBJ previous{};
    DWORD *pixels{};
    Bitmap(HDC reference, int w, int h) : dc(CreateCompatibleDC(reference))
    {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        void *data = nullptr;
        if (dc) {
            image = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &data, nullptr, 0);
            if (image)
                previous = SelectObject(dc, image);
            pixels = static_cast<DWORD *>(data);
        }
    }
    ~Bitmap()
    {
        if (previous) SelectObject(dc, previous);
        if (image) DeleteObject(image);
        if (dc) DeleteDC(dc);
    }
};

bool covers_monitor(HWND window, const RECT &monitor)
{
    if (!window || GetAncestor(window, GA_ROOT) == GetShellWindow() || IsIconic(window))
        return false;
    // Maximized applications still leave the taskbar usable.
    if (IsZoomed(window))
        return false;
    RECT area{};
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &area, sizeof(area))) &&
        area.left <= monitor.left && area.top <= monitor.top && area.right >= monitor.right &&
        area.bottom >= monitor.bottom;
}

void render_band(Band &band)
{
    const auto hide = [&] {
        if (IsWindowVisible(band.window))
            ShowWindow(band.window, SW_HIDE);
        band.dirty = true;
    };
    RECT bounds{};
    MONITORINFO monitor{sizeof(monitor), {}, {}, 0};
    const auto dpi = GetDpiForWindow(band.bar);
    if (!dpi || !IsWindowVisible(band.bar) || !GetWindowRect(band.bar, &bounds) ||
        !GetMonitorInfoW(MonitorFromWindow(band.bar, MONITOR_DEFAULTTONULL), &monitor) ||
        !IntersectRect(&bounds, &bounds, &monitor.rcMonitor) || covers_monitor(GetForegroundWindow(), monitor.rcMonitor)) {
        hide();
        return;
    }

    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    const bool vertical = height > width;
    const auto &screen = monitor.rcMonitor;
    const bool near_start = vertical ? bounds.left <= screen.left : bounds.top <= screen.top;
    const int length = vertical ? height : width;
    const int thickness = MulDiv(7, dpi, 96);
    const int depth = MulDiv(26, dpi, 96);
    if (length < depth * 2 || (vertical ? width : height) < MulDiv(24, dpi, 96)) {
        hide();
        return;
    }

    RECT sample = bounds, rim = bounds;
    if (vertical) {
        const int seam = near_start ? bounds.right : bounds.left;
        sample.left = near_start ? seam : seam - depth;
        sample.right = sample.left + depth;
        rim.left = near_start ? seam - thickness : seam;
        rim.right = rim.left + thickness;
    } else {
        const int seam = near_start ? bounds.bottom : bounds.top;
        sample.top = near_start ? seam : seam - depth;
        sample.bottom = sample.top + depth;
        rim.top = near_start ? seam - thickness : seam;
        rim.bottom = rim.top + thickness;
    }
    if (!EqualRect(&bounds, &band.bounds)) {
        band.bounds = bounds;
        band.dirty = true;
    }
    // Reflect the real desktop immediately across the inner taskbar edge.
    // Its sampling region excludes the rim and Explorer's icons, so it cannot feed back.
    const HDC desktop = GetDC(nullptr);
    if (!desktop)
        return;
    {
        const int sw = sample.right - sample.left, sh = sample.bottom - sample.top;
        const Bitmap input(desktop, sw, sh);
        if (input.pixels && BitBlt(input.dc, 0, 0, sw, sh, desktop, sample.left, sample.top, SRCCOPY)) {
            GdiFlush();
            band.source.resize(static_cast<size_t>(length) * depth);
            for (int y = 0; y < depth; ++y) {
                const int reflected = near_start ? y : depth - 1 - y;
                for (int x = 0; x < length; ++x) {
                    const auto offset = vertical ? x * sw + reflected : reflected * sw + x;
                    band.source[static_cast<size_t>(y) * length + x] = input.pixels[offset] | 0xff000000u;
                }
            }
        } else {
            ReleaseDC(nullptr, desktop);
            return;
        }
    }
    if (!band.dirty && band.source == band.previous) {
        ReleaseDC(nullptr, desktop);
        return;
    }
    band.optical = band.source;
    LiquidGlassConfig config;
    config.scale = -39.f;
    config.chroma = 4.f;
    config.map_blur = 5.f;
    config.blur = 2.f;
    config.radius = 4.f;
    config.border = .13f;
    config.tint_top = config.tint_bottom = band.rgb;
    config.tint_top_alpha = config.tint_bottom_alpha = band.alpha / 255.f;
    config.draw_glare = false;
    config.bottom_glow_alpha = 0;
    config.specular_alpha = .48f;
    config.border_alpha = .30f;
    const RECT strip{0, 0, length, depth};
    apply_liquid_glass_pixels(band.source.data(), length, depth, band.optical.data(), length, depth,
                              strip, dpi, config);
    const int out_w = rim.right - rim.left, out_h = rim.bottom - rim.top;
    const Bitmap output(desktop, out_w, out_h);
    if (output.pixels) {
        for (int y = 0; y < thickness; ++y) {
            const int row = near_start ? thickness - 1 - y : y;
            const unsigned alpha = 210u * (thickness - y) / thickness;
            for (int x = 0; x < length; ++x) {
                const auto pixel = band.optical[static_cast<size_t>(y) * length + x];
                const auto red = ((pixel >> 16) & 255u) * alpha / 255u;
                const auto green = ((pixel >> 8) & 255u) * alpha / 255u;
                const auto blue = (pixel & 255u) * alpha / 255u;
                output.pixels[vertical ? x * out_w + row : row * out_w + x] =
                    (alpha << 24) | (red << 16) | (green << 8) | blue;
            }
        }
        POINT where{rim.left, rim.top}, origin{};
        SIZE size{out_w, out_h};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        if (UpdateLayeredWindow(band.window, desktop, &where, &size, output.dc, &origin, 0, &blend, ULW_ALPHA)) {
            if (!IsWindowVisible(band.window) || band.dirty)
                SetWindowPos(band.window, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            band.previous.swap(band.source);
            band.dirty = false;
        }
    }
    ReleaseDC(nullptr, desktop);
}

LRESULT CALLBACK band_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (message == WM_TIMER && wparam == 1) {
        if (const auto band = reinterpret_cast<Band *>(GetWindowLongPtrW(window, GWLP_USERDATA)))
            render_band(*band);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

void set_taskbar_glass(std::vector<TaskbarGlassMaterial> styles)
{
    bands.erase(std::remove_if(bands.begin(), bands.end(), [&](const auto &band) {
        return std::none_of(styles.begin(), styles.end(), [&](const auto &style) { return style.bar == band->bar; });
    }), bands.end());
    if (styles.empty())
        return;
    const auto instance = GetModuleHandleW(nullptr);
    static const bool registered = [instance] {
        WNDCLASSW type{};
        type.lpfnWndProc = band_proc;
        type.hInstance = instance;
        type.lpszClassName = glass_class;
        return RegisterClassW(&type) != 0;
    }();
    if (!registered)
        return;
    for (const auto &style : styles) {
        auto found = std::find_if(bands.begin(), bands.end(), [&](const auto &item) { return item->bar == style.bar; });
        if (found == bands.end()) {
            auto item = std::make_unique<Band>();
            item->bar = style.bar;
            item->window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                WS_EX_TRANSPARENT, glass_class, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
            if (!item->window)
                continue;
            SetWindowLongPtrW(item->window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(item.get()));
            if (!SetTimer(item->window, 1, glass_sample_ms, nullptr))
                continue;
            bands.push_back(std::move(item));
            found = bands.end() - 1;
        }
        auto &band = **found;
        if (band.rgb != style.rgb || band.alpha != style.alpha) {
            band.rgb = style.rgb;
            band.alpha = style.alpha;
            band.dirty = true;
        }
        if (band.dirty)
            render_band(band);
    }
}

void stop_taskbar_glass()
{
    bands.clear();
}
