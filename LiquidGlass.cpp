#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <d2d1.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "LiquidGlass.h"

// Native implementation of the channel-separated displacement optics in
// deepika-builds/liquid-glass (MIT). See LiquidGlass.LICENSE.

namespace {
using Microsoft::WRL::ComPtr;

constexpr float kNormPackScale = 32767.0f;
constexpr int kMaskOne = 4096;
constexpr size_t displacement_cache_pixels = 6000000;
constexpr size_t displacement_cache_entries = 5;

struct ComInitGuard {
    bool should_uninit = false;
    ~ComInitGuard()
    {
        if (should_uninit)
            CoUninitialize();
    }
};

bool get_monitor_rect(HMONITOR monitor, RECT &rc_out)
{
    if (!monitor)
        monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        rc_out = mi.rcMonitor;
        return rc_out.right > rc_out.left && rc_out.bottom > rc_out.top;
    }
    const int w = GetSystemMetrics(SM_CXSCREEN);
    const int h = GetSystemMetrics(SM_CYSCREEN);
    rc_out = RECT{0, 0, w, h};
    return w > 0 && h > 0;
}

void collect_wallpaper_paths(std::vector<std::wstring> &paths)
{
    paths.clear();

    PWSTR roaming = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &roaming)) && roaming) {
        std::wstring transcoded(roaming);
        CoTaskMemFree(roaming);
        transcoded += L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper";
        if (GetFileAttributesW(transcoded.c_str()) != INVALID_FILE_ATTRIBUTES)
            paths.push_back(std::move(transcoded));
    }

    wchar_t reg_path[MAX_PATH * 2]{};
    DWORD bytes = sizeof(reg_path);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper",
                     RRF_RT_REG_SZ, nullptr, reg_path, &bytes) == ERROR_SUCCESS &&
        reg_path[0] != L'\0') {
        wchar_t expanded[MAX_PATH * 4]{};
        const DWORD n = ExpandEnvironmentStringsW(reg_path, expanded, ARRAYSIZE(expanded));
        std::wstring wp = (n > 0 && n < ARRAYSIZE(expanded)) ? expanded : reg_path;
        if (!wp.empty() && GetFileAttributesW(wp.c_str()) != INVALID_FILE_ATTRIBUTES)
            paths.push_back(std::move(wp));
    }
}

bool load_wic_wallpaper_cover(const std::wstring &path, int target_w, int target_h, std::vector<DWORD> &out_bgra)
{
    if (target_w <= 0 || target_h <= 0 || path.empty())
        return false;

    ComInitGuard com_guard;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (hr == CO_E_NOTINITIALIZED) {
        const HRESULT init_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(init_hr)) {
            com_guard.should_uninit = true;
            hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        }
    }
    if (FAILED(hr) || !factory)
        return false;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)) || !decoder)
        return false;

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame)
        return false;

    UINT src_w = 0, src_h = 0;
    if (FAILED(frame->GetSize(&src_w, &src_h)) || src_w == 0 || src_h == 0)
        return false;

    const double sx = static_cast<double>(target_w) / static_cast<double>(src_w);
    const double sy = static_cast<double>(target_h) / static_cast<double>(src_h);
    const double scale = (std::max)(sx, sy);
    const UINT scaled_w = (std::max)(static_cast<UINT>(target_w),
                                     static_cast<UINT>(std::lround(static_cast<double>(src_w) * scale)));
    const UINT scaled_h = (std::max)(static_cast<UINT>(target_h),
                                     static_cast<UINT>(std::lround(static_cast<double>(src_h) * scale)));

    ComPtr<IWICBitmapSource> source = frame;
    if (scaled_w != src_w || scaled_h != src_h) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || !scaler)
            return false;
        const WICBitmapInterpolationMode mode = (scaled_w < src_w || scaled_h < src_h)
                                                    ? WICBitmapInterpolationModeFant
                                                    : WICBitmapInterpolationModeCubic;
        if (FAILED(scaler->Initialize(frame.Get(), scaled_w, scaled_h, mode)))
            return false;
        source = scaler;
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) || !converter ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return false;

    const INT crop_x = std::clamp<INT>(static_cast<INT>((scaled_w - static_cast<UINT>(target_w)) / 2),
                                       0, static_cast<INT>(scaled_w) - target_w);
    const INT crop_y = std::clamp<INT>(static_cast<INT>((scaled_h - static_cast<UINT>(target_h)) / 2),
                                       0, static_cast<INT>(scaled_h) - target_h);
    WICRect crop_rc{crop_x, crop_y, target_w, target_h};

    const size_t total_pixels = static_cast<size_t>(target_w) * static_cast<size_t>(target_h);
    std::vector<DWORD> pixels(total_pixels);
    const UINT stride = static_cast<UINT>(target_w) * 4u;
    const UINT byte_size = stride * static_cast<UINT>(target_h);
    if (FAILED(converter->CopyPixels(&crop_rc, stride, byte_size, reinterpret_cast<BYTE *>(pixels.data()))))
        return false;

    for (size_t i = 0; i < total_pixels; ++i)
        pixels[i] |= 0xFF000000u;

    out_bgra = std::move(pixels);
    return true;
}

inline float rounded_rect_dist(float px, float py, float left, float top, float right, float bottom, float radius)
{
    const float hw = 0.5f * (right - left);
    const float hh = 0.5f * (bottom - top);
    const float r = std::clamp(radius, 0.0f, (std::min)(hw, hh));
    const float cx = 0.5f * (left + right);
    const float cy = 0.5f * (top + bottom);
    const float qx = std::fabs(px - cx) - (hw - r);
    const float qy = std::fabs(py - cy) - (hh - r);
    const float ox = (std::max)(qx, 0.0f);
    const float oy = (std::max)(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(qx, qy), 0.0f) - r;
}

inline float rounded_rect_sdf(float px, float py, float left, float top, float right, float bottom,
                              float radius, float &nx_out, float &ny_out)
{
    const float hw = 0.5f * (right - left);
    const float hh = 0.5f * (bottom - top);
    const float r = std::clamp(radius, 0.0f, (std::min)(hw, hh));
    const float dx = px - 0.5f * (left + right);
    const float dy = py - 0.5f * (top + bottom);
    const float sx = (dx < 0.0f) ? -1.0f : 1.0f;
    const float sy = (dy < 0.0f) ? -1.0f : 1.0f;
    const float qx = std::fabs(dx) - (hw - r);
    const float qy = std::fabs(dy) - (hh - r);
    const float ox = (std::max)(qx, 0.0f);
    const float oy = (std::max)(qy, 0.0f);
    const float out_len = std::sqrt(ox * ox + oy * oy);
    if (out_len > 1e-5f) {
        const float inv = 1.0f / out_len;
        nx_out = sx * ox * inv;
        ny_out = sy * oy * inv;
    } else if (qx > qy) {
        nx_out = sx;
        ny_out = 0.0f;
    } else {
        nx_out = 0.0f;
        ny_out = sy;
    }
    return out_len + (std::min)((std::max)(qx, qy), 0.0f) - r;
}

void box_blur_mask_pass(std::vector<int32_t> &buf, std::vector<int32_t> &tmp,
                        std::vector<int32_t> &prefix, std::vector<int32_t> &col_sum,
                        int w, int h, int r)
{
    if (r <= 0 || w <= 0 || h <= 0)
        return;
    const int k = 2 * r + 1;
    const int half_k = k / 2;

    // Horizontal pass: buf -> tmp
    prefix.resize(static_cast<size_t>(w) + 1);
    for (int y = 0; y < h; ++y) {
        const int32_t *src = &buf[static_cast<size_t>(y) * w];
        int32_t *dst = &tmp[static_cast<size_t>(y) * w];
        prefix[0] = 0;
        for (int x = 0; x < w; ++x)
            prefix[static_cast<size_t>(x) + 1] = prefix[static_cast<size_t>(x)] + src[x];
        const int32_t edge_l = src[0];
        const int32_t edge_r = src[w - 1];
        for (int x = 0; x < w; ++x) {
            const int lo = x - r;
            const int hi = x + r;
            const int left_pad = (lo < 0) ? -lo : 0;
            const int right_pad = (hi >= w) ? (hi - (w - 1)) : 0;
            const int lo_c = (lo < 0) ? 0 : lo;
            const int hi_c = (hi >= w) ? (w - 1) : hi;
            const int32_t sum = left_pad * edge_l + right_pad * edge_r +
                                (prefix[static_cast<size_t>(hi_c) + 1] - prefix[static_cast<size_t>(lo_c)]);
            dst[x] = (sum + half_k) / k;
        }
    }

    // Vertical pass (row-major): tmp -> buf
    col_sum.assign(static_cast<size_t>(w), 0);
    const int32_t *row0 = tmp.data();
    for (int x = 0; x < w; ++x)
        col_sum[static_cast<size_t>(x)] = static_cast<int32_t>(r + 1) * row0[x];
    for (int dy = 1; dy <= r; ++dy) {
        const int sy = (std::min)(dy, h - 1);
        const int32_t *srow = &tmp[static_cast<size_t>(sy) * w];
        for (int x = 0; x < w; ++x)
            col_sum[static_cast<size_t>(x)] += srow[x];
    }
    for (int y = 0; y < h; ++y) {
        int32_t *dst = &buf[static_cast<size_t>(y) * w];
        for (int x = 0; x < w; ++x)
            dst[x] = (col_sum[static_cast<size_t>(x)] + half_k) / k;
        if (y + 1 < h) {
            const int sub_y = (std::max)(0, y - r);
            const int add_y = (std::min)(h - 1, y + 1 + r);
            const int32_t *s_sub = &tmp[static_cast<size_t>(sub_y) * w];
            const int32_t *s_add = &tmp[static_cast<size_t>(add_y) * w];
            for (int x = 0; x < w; ++x)
                col_sum[static_cast<size_t>(x)] += s_add[x] - s_sub[x];
        }
    }
}

void box_blur_bgra_pass(std::vector<DWORD> &buf, std::vector<DWORD> &tmp,
                        std::vector<uint32_t> &prefix_rgba, std::vector<uint32_t> &col_rgba,
                        int w, int h, int r)
{
    if (r <= 0 || w <= 0 || h <= 0)
        return;
    const uint32_t k = static_cast<uint32_t>(2 * r + 1);
    const uint32_t half_k = k / 2;

    prefix_rgba.resize((static_cast<size_t>(w) + 1) * 4);
    for (int y = 0; y < h; ++y) {
        const DWORD *src = &buf[static_cast<size_t>(y) * w];
        DWORD *dst = &tmp[static_cast<size_t>(y) * w];
        prefix_rgba[0] = prefix_rgba[1] = prefix_rgba[2] = prefix_rgba[3] = 0;
        for (int x = 0; x < w; ++x) {
            const DWORD px = src[x];
            const size_t base = static_cast<size_t>(x) * 4;
            prefix_rgba[base + 4] = prefix_rgba[base + 0] + (px & 0xFFu);
            prefix_rgba[base + 5] = prefix_rgba[base + 1] + ((px >> 8) & 0xFFu);
            prefix_rgba[base + 6] = prefix_rgba[base + 2] + ((px >> 16) & 0xFFu);
            prefix_rgba[base + 7] = prefix_rgba[base + 3] + ((px >> 24) & 0xFFu);
        }
        const DWORD p0 = src[0];
        const DWORD p1 = src[w - 1];
        const uint32_t b0 = p0 & 0xFFu, g0 = (p0 >> 8) & 0xFFu, r0 = (p0 >> 16) & 0xFFu, a0 = (p0 >> 24) & 0xFFu;
        const uint32_t b1 = p1 & 0xFFu, g1 = (p1 >> 8) & 0xFFu, r1 = (p1 >> 16) & 0xFFu, a1 = (p1 >> 24) & 0xFFu;
        for (int x = 0; x < w; ++x) {
            const int lo = x - r;
            const int hi = x + r;
            const uint32_t lp = static_cast<uint32_t>((lo < 0) ? -lo : 0);
            const uint32_t rp = static_cast<uint32_t>((hi >= w) ? (hi - (w - 1)) : 0);
            const size_t lo_i = static_cast<size_t>((lo < 0) ? 0 : lo) * 4;
            const size_t hi_i = static_cast<size_t>((hi >= w) ? (w - 1) : hi) * 4 + 4;
            const uint32_t sb = lp * b0 + rp * b1 + (prefix_rgba[hi_i + 0] - prefix_rgba[lo_i + 0]);
            const uint32_t sg = lp * g0 + rp * g1 + (prefix_rgba[hi_i + 1] - prefix_rgba[lo_i + 1]);
            const uint32_t sr = lp * r0 + rp * r1 + (prefix_rgba[hi_i + 2] - prefix_rgba[lo_i + 2]);
            const uint32_t sa = lp * a0 + rp * a1 + (prefix_rgba[hi_i + 3] - prefix_rgba[lo_i + 3]);
            const uint32_t ob = (sb + half_k) / k;
            const uint32_t og = (sg + half_k) / k;
            const uint32_t or_ = (sr + half_k) / k;
            const uint32_t oa = (sa + half_k) / k;
            dst[x] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }

    col_rgba.assign(static_cast<size_t>(w) * 4, 0);
    const DWORD *row0 = tmp.data();
    const uint32_t r_init = static_cast<uint32_t>(r + 1);
    for (int x = 0; x < w; ++x) {
        const DWORD px = row0[x];
        const size_t idx = static_cast<size_t>(x) * 4;
        col_rgba[idx + 0] = r_init * (px & 0xFFu);
        col_rgba[idx + 1] = r_init * ((px >> 8) & 0xFFu);
        col_rgba[idx + 2] = r_init * ((px >> 16) & 0xFFu);
        col_rgba[idx + 3] = r_init * ((px >> 24) & 0xFFu);
    }
    for (int dy = 1; dy <= r; ++dy) {
        const int sy = (std::min)(dy, h - 1);
        const DWORD *srow = &tmp[static_cast<size_t>(sy) * w];
        for (int x = 0; x < w; ++x) {
            const DWORD px = srow[x];
            const size_t idx = static_cast<size_t>(x) * 4;
            col_rgba[idx + 0] += px & 0xFFu;
            col_rgba[idx + 1] += (px >> 8) & 0xFFu;
            col_rgba[idx + 2] += (px >> 16) & 0xFFu;
            col_rgba[idx + 3] += (px >> 24) & 0xFFu;
        }
    }
    for (int y = 0; y < h; ++y) {
        DWORD *dst = &buf[static_cast<size_t>(y) * w];
        for (int x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(x) * 4;
            const uint32_t ob = (col_rgba[idx + 0] + half_k) / k;
            const uint32_t og = (col_rgba[idx + 1] + half_k) / k;
            const uint32_t or_ = (col_rgba[idx + 2] + half_k) / k;
            const uint32_t oa = (col_rgba[idx + 3] + half_k) / k;
            dst[x] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
        if (y + 1 < h) {
            const int sub_y = (std::max)(0, y - r);
            const int add_y = (std::min)(h - 1, y + 1 + r);
            const DWORD *s_sub = &tmp[static_cast<size_t>(sub_y) * w];
            const DWORD *s_add = &tmp[static_cast<size_t>(add_y) * w];
            for (int x = 0; x < w; ++x) {
                const DWORD ps = s_sub[x];
                const DWORD pa = s_add[x];
                const size_t idx = static_cast<size_t>(x) * 4;
                col_rgba[idx + 0] += (pa & 0xFFu) - (ps & 0xFFu);
                col_rgba[idx + 1] += ((pa >> 8) & 0xFFu) - ((ps >> 8) & 0xFFu);
                col_rgba[idx + 2] += ((pa >> 16) & 0xFFu) - ((ps >> 16) & 0xFFu);
                col_rgba[idx + 3] += ((pa >> 24) & 0xFFu) - ((ps >> 24) & 0xFFu);
            }
        }
    }
}

struct DispMapKey {
    int w;
    int h;
    int radius_x10;
    int border_x1000;
    int map_blur_px;
    bool operator==(const DispMapKey &o) const
    {
        return w == o.w && h == o.h && radius_x10 == o.radius_x10 &&
               border_x1000 == o.border_x1000 && map_blur_px == o.map_blur_px;
    }
};

struct DispOffset {
    int16_t nx;
    int16_t ny;
};

struct DispMap {
    DispMapKey key;
    std::vector<DispOffset> offsets;
};

std::mutex g_disp_cache_mutex;
std::list<std::shared_ptr<const DispMap>> g_disp_cache;

std::shared_ptr<const DispMap> get_displacement_map(int w, int h, float radius_px, float border, int map_blur_px)
{
    const DispMapKey key{
        w, h,
        static_cast<int>(std::lround(radius_px * 10.0f)),
        static_cast<int>(std::lround(border * 1000.0f)),
        (std::max)(1, map_blur_px)};

    {
        std::lock_guard<std::mutex> lock(g_disp_cache_mutex);
        for (auto it = g_disp_cache.begin(); it != g_disp_cache.end(); ++it) {
            if ((*it)->key == key) {
                if (it != g_disp_cache.begin())
                    g_disp_cache.splice(g_disp_cache.begin(), g_disp_cache, it);
                return *it;
            }
        }
    }

    const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<int32_t> mask(total, 0);
    const float inset = std::clamp(border, 0.0f, 0.45f) * static_cast<float>((std::min)(w, h));
    const float inner_l = inset;
    const float inner_t = inset;
    const float inner_r = (std::max)(inner_l + 1.0f, static_cast<float>(w) - inset);
    const float inner_b = (std::max)(inner_t + 1.0f, static_cast<float>(h) - inset);
    const float inner_rad = (std::max)(2.0f, radius_px - inset);

    for (int y = 0; y < h; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        int32_t *row = &mask[static_cast<size_t>(y) * w];
        for (int x = 0; x < w; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            const float d = rounded_rect_dist(px, py, inner_l, inner_t, inner_r, inner_b, inner_rad);
            if (d <= -0.5f) {
                row[x] = kMaskOne;
            } else if (d < 0.5f) {
                row[x] = static_cast<int32_t>(std::lround((0.5f - d) * static_cast<float>(kMaskOne)));
            }
        }
    }

    std::vector<int32_t> tmp(total);
    std::vector<int32_t> prefix;
    std::vector<int32_t> col_sum;
    const int r_pass = (key.map_blur_px <= 2) ? key.map_blur_px : (key.map_blur_px + 1) / 2;
    box_blur_mask_pass(mask, tmp, prefix, col_sum, w, h, r_pass);
    if (key.map_blur_px > 2)
        box_blur_mask_pass(mask, tmp, prefix, col_sum, w, h, r_pass);

    auto map = std::make_shared<DispMap>();
    map->key = key;
    map->offsets.resize(total);

    // Use the upstream neutral layer opacity of 0.93 so interior text/artwork stays sharp while rim bulges smoothly.
    constexpr float kNeutralOpacity = 0.93f;
    const float inv_w = (w > 1) ? (255.0f / static_cast<float>(w - 1)) : 0.0f;
    const float inv_h = (h > 1) ? (255.0f / static_cast<float>(h - 1)) : 0.0f;
    const float inv_mask = 1.0f / static_cast<float>(kMaskOne);

    for (int y = 0; y < h; ++y) {
        const float by = (h > 1) ? (static_cast<float>(y) * inv_h) : 128.0f;
        const int32_t *mrow = &mask[static_cast<size_t>(y) * w];
        DispOffset *orow = &map->offsets[static_cast<size_t>(y) * w];
        for (int x = 0; x < w; ++x) {
            const float rx = (w > 1) ? (static_cast<float>(x) * inv_w) : 128.0f;
            const float eff_alpha = static_cast<float>(mrow[x]) * inv_mask * kNeutralOpacity;
            const float one_minus = 1.0f - eff_alpha;
            const float final_rx = rx * one_minus + 128.0f * eff_alpha;
            const float final_by = by * one_minus + 128.0f * eff_alpha;
            const float norm_x = (final_rx - 128.0f) / 255.0f;
            const float norm_y = (final_by - 128.0f) / 255.0f;
            orow[x].nx = static_cast<int16_t>(std::lround(std::clamp(norm_x, -0.55f, 0.55f) * kNormPackScale));
            orow[x].ny = static_cast<int16_t>(std::lround(std::clamp(norm_y, -0.55f, 0.55f) * kNormPackScale));
        }
    }

    {
        std::lock_guard<std::mutex> lock(g_disp_cache_mutex);
        for (const auto &existing : g_disp_cache) {
            if (existing->key == key)
                return existing;
        }
        size_t cached_pixels = 0, cached_entries = 0;
        g_disp_cache.push_front(map);
        for (auto it = g_disp_cache.begin(); it != g_disp_cache.end(); ++it) {
            cached_pixels += (*it)->offsets.size();
            ++cached_entries;
            if (cached_entries > 1 && (cached_pixels > displacement_cache_pixels ||
                                       cached_entries > displacement_cache_entries)) {
                g_disp_cache.erase(it, g_disp_cache.end());
                break;
            }
        }
    }
    return map;
}

inline float sample_channel_bilinear(const DWORD *buf, int bw, int bh, float fx, float fy, int shift)
{
    const float cx = std::clamp(fx, 0.0f, static_cast<float>(bw - 1));
    const float cy = std::clamp(fy, 0.0f, static_cast<float>(bh - 1));
    const int x0 = static_cast<int>(cx);
    const int y0 = static_cast<int>(cy);
    const int x1 = (std::min)(x0 + 1, bw - 1);
    const int y1 = (std::min)(y0 + 1, bh - 1);
    const float tx = cx - static_cast<float>(x0);
    const float ty = cy - static_cast<float>(y0);
    const DWORD *row0 = &buf[static_cast<size_t>(y0) * bw];
    const DWORD *row1 = &buf[static_cast<size_t>(y1) * bw];
    const float c00 = static_cast<float>((row0[x0] >> shift) & 0xFFu);
    const float c10 = static_cast<float>((row0[x1] >> shift) & 0xFFu);
    const float c01 = static_cast<float>((row1[x0] >> shift) & 0xFFu);
    const float c11 = static_cast<float>((row1[x1] >> shift) & 0xFFu);
    const float top = c00 + (c10 - c00) * tx;
    const float bot = c01 + (c11 - c01) * tx;
    return top + (bot - top) * ty;
}
} // namespace

bool LiquidGlassBackdrop::ensure_wallpaper_monitor(HMONITOR monitor)
{
    RECT rc{};
    if (!get_monitor_rect(monitor, rc))
        return false;
    const int mon_w = rc.right - rc.left;
    const int mon_h = rc.bottom - rc.top;

    if (loaded_wallpaper && ready() && origin_x == rc.left && origin_y == rc.top &&
        buf_w == mon_w && buf_h == mon_h)
        return true;

    std::vector<std::wstring> paths;
    collect_wallpaper_paths(paths);
    for (const auto &path : paths) {
        std::vector<DWORD> pixels;
        if (load_wic_wallpaper_cover(path, mon_w, mon_h, pixels)) {
            buf = std::move(pixels);
            origin_x = rc.left;
            origin_y = rc.top;
            buf_w = mon_w;
            buf_h = mon_h;
            loaded_wallpaper = true;
            loaded_capture = false;
            last_refresh = GetTickCount64();
            return true;
        }
    }
    return false;
}

bool LiquidGlassBackdrop::capture_screen_behind(HMONITOR monitor, bool exclude_foreground_if_hidden)
{
    (void)exclude_foreground_if_hidden;

    RECT rc{};
    if (!get_monitor_rect(monitor, rc))
        return false;
    const int mon_w = rc.right - rc.left;
    const int mon_h = rc.bottom - rc.top;
    const ULONGLONG now = GetTickCount64();

    if (loaded_capture && ready() && origin_x == rc.left && origin_y == rc.top &&
        buf_w == mon_w && buf_h == mon_h && (now - last_refresh) < 80)
        return true;

    HDC screen_dc = GetDC(nullptr);
    if (!screen_dc)
        return ensure_wallpaper_monitor(monitor);

    HDC mem_dc = CreateCompatibleDC(screen_dc);
    if (!mem_dc) {
        ReleaseDC(nullptr, screen_dc);
        return ensure_wallpaper_monitor(monitor);
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = mon_w;
    bmi.bmiHeader.biHeight = -mon_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *dib_bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &dib_bits, nullptr, 0);
    if (!dib || !dib_bits) {
        if (dib)
            DeleteObject(dib);
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return ensure_wallpaper_monitor(monitor);
    }

    HGDIOBJ old_obj = SelectObject(mem_dc, dib);
    const BOOL blt_ok = BitBlt(mem_dc, 0, 0, mon_w, mon_h, screen_dc, rc.left, rc.top, SRCCOPY);
    GdiFlush();

    bool has_nonzero = false;
    const size_t total = static_cast<size_t>(mon_w) * static_cast<size_t>(mon_h);
    const DWORD *src_px = static_cast<const DWORD *>(dib_bits);
    if (blt_ok) {
        for (size_t i = 0; i < total; ++i) {
            if (src_px[i] != 0) {
                has_nonzero = true;
                break;
            }
        }
    }

    if (blt_ok && has_nonzero) {
        buf.resize(total);
        for (size_t i = 0; i < total; ++i)
            buf[i] = src_px[i] | 0xFF000000u;
        origin_x = rc.left;
        origin_y = rc.top;
        buf_w = mon_w;
        buf_h = mon_h;
        loaded_capture = true;
        loaded_wallpaper = false;
        last_refresh = now;
    }

    SelectObject(mem_dc, old_obj);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);

    if (!blt_ok || !has_nonzero)
        return ensure_wallpaper_monitor(monitor);

    return true;
}

bool LiquidGlassBackdrop::sample_region(int screen_x, int screen_y, int width, int height,
                                        std::vector<DWORD> &out_bgra) const
{
    if (!ready() || (!loaded_capture && !loaded_wallpaper) || width <= 0 || height <= 0) {
        out_bgra.clear();
        return false;
    }

    out_bgra.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    const int rel_x0 = screen_x - origin_x;
    const int rel_y0 = screen_y - origin_y;

    for (int y = 0; y < height; ++y) {
        const int sy = std::clamp(rel_y0 + y, 0, buf_h - 1);
        const DWORD *src_row = &buf[static_cast<size_t>(sy) * buf_w];
        DWORD *dst_row = &out_bgra[static_cast<size_t>(y) * width];
        if (rel_x0 >= 0 && rel_x0 + width <= buf_w) {
            std::memcpy(dst_row, src_row + rel_x0, static_cast<size_t>(width) * sizeof(DWORD));
        } else {
            for (int x = 0; x < width; ++x) {
                const int sx = std::clamp(rel_x0 + x, 0, buf_w - 1);
                dst_row[x] = src_row[sx];
            }
        }
    }
    return true;
}

void LiquidGlassBackdrop::invalidate()
{
    std::vector<DWORD>().swap(buf);
    origin_x = 0;
    origin_y = 0;
    buf_w = 0;
    buf_h = 0;
    loaded_wallpaper = false;
    loaded_capture = false;
    last_refresh = 0;
}

void apply_liquid_glass_pixels(
    const DWORD *src_bgra, int src_w, int src_h,
    DWORD *dst_bgra, int dst_w, int dst_h,
    RECT region_px,
    UINT dpi,
    const LiquidGlassConfig &cfg,
    bool clear_outside_alpha)
{
    if (!src_bgra || !dst_bgra || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
        return;
    const int w = static_cast<int>(region_px.right - region_px.left);
    const int h = static_cast<int>(region_px.bottom - region_px.top);
    if (w <= 0 || h <= 0)
        return;

    const float dpi_scale = static_cast<float>(dpi ? dpi : 96u) / 96.0f;
    const float radius_px = (std::max)(0.0f, cfg.radius * dpi_scale);
    const float scale_px = cfg.scale * dpi_scale;
    const float chroma_px = cfg.chroma * dpi_scale;
    const int map_blur_px = (std::max)(1, static_cast<int>(std::lround(cfg.map_blur * dpi_scale)));
    const int blur_px = (std::max)(0, static_cast<int>(std::lround(cfg.blur * dpi_scale)));

    const auto disp = scale_px || chroma_px ?
        get_displacement_map(w, h, radius_px, cfg.border, map_blur_px) : nullptr;

    int src_off_x = 0;
    int src_off_y = 0;
    if (src_w == dst_w && src_h == dst_h) {
        src_off_x = static_cast<int>(region_px.left);
        src_off_y = static_cast<int>(region_px.top);
    } else if (src_w == w && src_h == h) {
        src_off_x = 0;
        src_off_y = 0;
    } else if (region_px.left >= 0 && region_px.top >= 0 &&
               region_px.right <= src_w && region_px.bottom <= src_h) {
        src_off_x = static_cast<int>(region_px.left);
        src_off_y = static_cast<int>(region_px.top);
    } else {
        src_off_x = (src_w - w) / 2;
        src_off_y = (src_h - h) / 2;
    }

    const float max_disp = std::fabs(scale_px) * 0.55f + std::fabs(chroma_px) * 1.2f;
    const int pad = std::clamp((std::max)(blur_px * 2, static_cast<int>(std::ceil(max_disp)) + 4), 4, 128);
    const int bw = w + 2 * pad;
    const int bh = h + 2 * pad;

    std::vector<DWORD> blurred(static_cast<size_t>(bw) * static_cast<size_t>(bh));
    for (int by = 0; by < bh; ++by) {
        const int sy = std::clamp(src_off_y + by - pad, 0, src_h - 1);
        const DWORD *srow = &src_bgra[static_cast<size_t>(sy) * src_w];
        DWORD *brow = &blurred[static_cast<size_t>(by) * bw];
        for (int bx = 0; bx < bw; ++bx) {
            const int sx = std::clamp(src_off_x + bx - pad, 0, src_w - 1);
            brow[bx] = srow[sx];
        }
    }

    if (blur_px > 0) {
        std::vector<DWORD> tmp(blurred.size());
        std::vector<uint32_t> prefix_rgba;
        std::vector<uint32_t> col_rgba;
        if (blur_px <= 1) {
            box_blur_bgra_pass(blurred, tmp, prefix_rgba, col_rgba, bw, bh, 1);
        } else {
            const int r = (std::max)(1, static_cast<int>(std::lround(static_cast<float>(blur_px) * 0.85f)));
            box_blur_bgra_pass(blurred, tmp, prefix_rgba, col_rgba, bw, bh, r);
            box_blur_bgra_pass(blurred, tmp, prefix_rgba, col_rgba, bw, bh, r);
        }
    }

    const float top_r = static_cast<float>((cfg.tint_top >> 16) & 0xFFu);
    const float top_g = static_cast<float>((cfg.tint_top >> 8) & 0xFFu);
    const float top_b = static_cast<float>(cfg.tint_top & 0xFFu);
    const float bot_r = static_cast<float>((cfg.tint_bottom >> 16) & 0xFFu);
    const float bot_g = static_cast<float>((cfg.tint_bottom >> 8) & 0xFFu);
    const float bot_b = static_cast<float>(cfg.tint_bottom & 0xFFu);

    const float glare_cx = cfg.glare_x * static_cast<float>(w);
    const float glare_cy = cfg.glare_y * static_cast<float>(h);
    const float glare_rad = 160.0f * dpi_scale;
    const float inv_glare_rad = (glare_rad > 1e-3f) ? (1.0f / glare_rad) : 0.0f;
    const float bottom_glow_h = 18.0f * dpi_scale;
    const float inv_norm_pack = 1.0f / kNormPackScale;
    const float inv_hm1 = (h > 1) ? (1.0f / static_cast<float>(h - 1)) : 0.0f;
    const float spec_fade_h = (std::max)(1.0f, 0.45f * static_cast<float>(h));
    const bool apply_sat = std::fabs(cfg.saturate - 1.0f) >= 0.001f;

    const float scale_g = scale_px + chroma_px;
    const float scale_b = scale_px + 2.0f * chroma_px;
    const int corner_band = static_cast<int>(std::ceil(radius_px)) + 3;

    for (int ly = 0; ly < h; ++ly) {
        const int dy = static_cast<int>(region_px.top) + ly;
        if (dy < 0 || dy >= dst_h)
            continue;

        const float py = static_cast<float>(ly) + 0.5f;
        const float vt = static_cast<float>(ly) * inv_hm1;
        const float tint_r = top_r + (bot_r - top_r) * vt;
        const float tint_g = top_g + (bot_g - top_g) * vt;
        const float tint_b = top_b + (bot_b - top_b) * vt;
        const float tint_a = std::clamp(cfg.tint_top_alpha + (cfg.tint_bottom_alpha - cfg.tint_top_alpha) * vt, 0.0f, 1.0f);
        const float inv_tint_a = 1.0f - tint_a;

        float bottom_a = 0.0f;
        if (cfg.bottom_glow_alpha > 0.0f && static_cast<float>(ly) > static_cast<float>(h) - bottom_glow_h) {
            const float bt = std::clamp((static_cast<float>(ly) - (static_cast<float>(h) - bottom_glow_h)) /
                                            (std::max)(1.0f, bottom_glow_h),
                                        0.0f, 1.0f);
            bottom_a = std::clamp(cfg.bottom_glow_alpha * bt * bt, 0.0f, 1.0f);
        }
        const float side_spec = (std::max)(0.0f, 1.0f - static_cast<float>(ly) / spec_fade_h);
        const bool row_near_edge = (ly < 3 || ly >= h - 3);
        const bool row_in_corner = (ly < corner_band || ly >= h - corner_band);
        const float gdy = py - glare_cy;
        const bool row_has_glare = cfg.draw_glare && inv_glare_rad > 0.0f && std::fabs(gdy) < glare_rad;
        const float glare_rad_sq = glare_rad * glare_rad;
        const float gdy_sq = gdy * gdy;

        const DispOffset *drow = disp ? disp->offsets.data() + static_cast<size_t>(ly) * w : nullptr;
        const DWORD *flat_row = &blurred[static_cast<size_t>(ly + pad) * bw + pad];
        DWORD *dst_row = &dst_bgra[static_cast<size_t>(dy) * dst_w];

        for (int lx = 0; lx < w; ++lx) {
            const int dx = static_cast<int>(region_px.left) + lx;
            if (dx < 0 || dx >= dst_w)
                continue;

            const float px = static_cast<float>(lx) + 0.5f;
            const bool need_sdf = row_near_edge || (lx < 3 || lx >= w - 3) ||
                                  (row_in_corner && (lx < corner_band || lx >= w - corner_band));

            float dist = -10.0f;
            float nrm_x = 0.0f, nrm_y = 0.0f;
            float coverage = 1.0f;
            if (need_sdf) {
                dist = rounded_rect_sdf(px, py, 0.0f, 0.0f,
                                        static_cast<float>(w), static_cast<float>(h),
                                        radius_px, nrm_x, nrm_y);
                coverage = std::clamp(0.5f - dist, 0.0f, 1.0f);
                if (coverage <= 0.0f) {
                    if (clear_outside_alpha)
                        dst_row[dx] = 0x00000000u;
                    continue;
                }
            }

            const float norm_x = drow ? static_cast<float>(drow[lx].nx) * inv_norm_pack : 0.f;
            const float norm_y = drow ? static_cast<float>(drow[lx].ny) * inv_norm_pack : 0.f;

            float r, g, b;
            if (std::fabs(norm_x) < 0.002f && std::fabs(norm_y) < 0.002f) {
                const DWORD fp = flat_row[lx];
                b = static_cast<float>(fp & 0xFFu);
                g = static_cast<float>((fp >> 8) & 0xFFu);
                r = static_cast<float>((fp >> 16) & 0xFFu);
            } else {
                const float bx = static_cast<float>(lx + pad);
                const float by = static_cast<float>(ly + pad);
                r = sample_channel_bilinear(blurred.data(), bw, bh, bx + norm_x * scale_px, by + norm_y * scale_px, 16);
                g = sample_channel_bilinear(blurred.data(), bw, bh, bx + norm_x * scale_g, by + norm_y * scale_g, 8);
                b = sample_channel_bilinear(blurred.data(), bw, bh, bx + norm_x * scale_b, by + norm_y * scale_b, 0);
            }

            if (apply_sat) {
                const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                r = std::clamp(luma + cfg.saturate * (r - luma), 0.0f, 255.0f);
                g = std::clamp(luma + cfg.saturate * (g - luma), 0.0f, 255.0f);
                b = std::clamp(luma + cfg.saturate * (b - luma), 0.0f, 255.0f);
            }

            r = r * inv_tint_a + tint_r * tint_a;
            g = g * inv_tint_a + tint_g * tint_a;
            b = b * inv_tint_a + tint_b * tint_a;

            if (row_has_glare) {
                const float gdx = px - glare_cx;
                const float d_sq = gdx * gdx + gdy_sq;
                if (d_sq < glare_rad_sq) {
                    const float t = 1.0f - std::sqrt(d_sq) * inv_glare_rad;
                    const float ga = 0.18f * t * t * (3.0f - 2.0f * t);
                    const float inv_ga = 1.0f - ga;
                    r = r * inv_ga + 255.0f * ga;
                    g = g * inv_ga + 255.0f * ga;
                    b = b * inv_ga + 255.0f * ga;
                }
            }

            if (bottom_a > 0.0f) {
                const float inv_ba = 1.0f - bottom_a;
                r = r * inv_ba + 255.0f * bottom_a;
                g = g * inv_ba + 255.0f * bottom_a;
                b = b * inv_ba + 255.0f * bottom_a;
            }

            if (need_sdf) {
                if (dist > -1.35f && cfg.border_alpha > 0.0f) {
                    const float bw_a = (dist >= -1.15f) ? 1.0f : std::clamp((dist + 1.35f) * 5.0f, 0.0f, 1.0f);
                    const float ba = std::clamp(cfg.border_alpha * bw_a, 0.0f, 1.0f);
                    const float inv_ba = 1.0f - ba;
                    r = r * inv_ba + 255.0f * ba;
                    g = g * inv_ba + 255.0f * ba;
                    b = b * inv_ba + 255.0f * ba;
                }

                if (dist > -2.0f && cfg.specular_alpha > 0.0f) {
                    const float up_n = (std::max)(0.0f, -nrm_y);
                    const float top_fac = (std::max)(up_n, side_spec * 0.45f);
                    if (top_fac > 0.0f) {
                        const float rim_w = (dist >= -1.0f) ? 1.0f : std::clamp(dist + 2.0f, 0.0f, 1.0f);
                        const float sa = std::clamp(cfg.specular_alpha * top_fac * rim_w, 0.0f, 1.0f);
                        const float inv_sa = 1.0f - sa;
                        r = r * inv_sa + 255.0f * sa;
                        g = g * inv_sa + 255.0f * sa;
                        b = b * inv_sa + 255.0f * sa;
                    }
                }
            }

            r = std::clamp(r, 0.0f, 255.0f);
            g = std::clamp(g, 0.0f, 255.0f);
            b = std::clamp(b, 0.0f, 255.0f);

            if (clear_outside_alpha || coverage >= 1.0f) {
                const DWORD oa = static_cast<DWORD>(coverage * 255.0f + 0.5f);
                const DWORD or_ = static_cast<DWORD>(r * coverage + 0.5f);
                const DWORD og = static_cast<DWORD>(g * coverage + 0.5f);
                const DWORD ob = static_cast<DWORD>(b * coverage + 0.5f);
                dst_row[dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
            } else {
                const DWORD dp = dst_row[dx];
                const float da = static_cast<float>((dp >> 24) & 0xFFu);
                const float dr = static_cast<float>((dp >> 16) & 0xFFu);
                const float dg = static_cast<float>((dp >> 8) & 0xFFu);
                const float db = static_cast<float>(dp & 0xFFu);
                const float inv_cov = 1.0f - coverage;
                const DWORD oa = static_cast<DWORD>(std::clamp(coverage * 255.0f + da * inv_cov + 0.5f, 0.0f, 255.0f));
                const DWORD or_ = static_cast<DWORD>(std::clamp(r * coverage + dr * inv_cov + 0.5f, 0.0f, 255.0f));
                const DWORD og = static_cast<DWORD>(std::clamp(g * coverage + dg * inv_cov + 0.5f, 0.0f, 255.0f));
                const DWORD ob = static_cast<DWORD>(std::clamp(b * coverage + db * inv_cov + 0.5f, 0.0f, 255.0f));
                dst_row[dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
            }
        }
    }
}

bool apply_liquid_glass_dc_region(
    HDC dc, int dc_w, int dc_h,
    RECT region_px, UINT dpi,
    const LiquidGlassConfig &cfg)
{
    if (!dc || dc_w <= 0 || dc_h <= 0 ||
        region_px.right <= region_px.left || region_px.bottom <= region_px.top)
        return false;

    if (region_px.right <= 0 || region_px.bottom <= 0 ||
        region_px.left >= dc_w || region_px.top >= dc_h)
        return false;

    HBITMAP bmp = static_cast<HBITMAP>(GetCurrentObject(dc, OBJ_BITMAP));
    if (!bmp)
        return false;

    GdiFlush();

    DIBSECTION ds{};
    const int obj_sz = GetObjectW(bmp, sizeof(ds), &ds);
    const int bmp_w = (obj_sz >= static_cast<int>(sizeof(BITMAP))) ? ds.dsBm.bmWidth : 0;
    const int bmp_h = (obj_sz >= static_cast<int>(sizeof(BITMAP))) ? ds.dsBm.bmHeight : 0;
    if (bmp_w <= 0 || bmp_h <= 0)
        return false;

    const int surf_w = (std::min)(dc_w, bmp_w);
    const int surf_h = (std::min)(dc_h, bmp_h);

    const float dpi_scale = static_cast<float>(dpi ? dpi : 96u) / 96.0f;
    const int pad = std::clamp(
        (std::max)(static_cast<int>(std::ceil(std::fabs(cfg.blur * dpi_scale) * 2.0f)),
                   static_cast<int>(std::ceil((std::fabs(cfg.scale) * 0.55f + std::fabs(cfg.chroma) * 1.2f) * dpi_scale)) + 4),
        4, 128);

    const int sx0 = (std::max)(0, static_cast<int>(region_px.left) - pad);
    const int sy0 = (std::max)(0, static_cast<int>(region_px.top) - pad);
    const int sx1 = (std::min)(surf_w, static_cast<int>(region_px.right) + pad);
    const int sy1 = (std::min)(surf_h, static_cast<int>(region_px.bottom) + pad);
    const int sw = sx1 - sx0;
    const int sh = sy1 - sy0;
    if (sw <= 0 || sh <= 0)
        return false;

    std::vector<DWORD> src_buf(static_cast<size_t>(sw) * static_cast<size_t>(sh));
    std::vector<DWORD> dst_buf(static_cast<size_t>(sw) * static_cast<size_t>(sh));

    HBITMAP scratch = CreateBitmap(1, 1, 1, 32, nullptr);
    if (!scratch)
        return false;
    HGDIOBJ prev = SelectObject(dc, scratch);
    if (!prev) {
        DeleteObject(scratch);
        return false;
    }

    std::vector<DWORD> full(static_cast<size_t>(bmp_w) * static_cast<size_t>(bmp_h));
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = bmp_w;
    bmi.bmiHeader.biHeight = -bmp_h; // Always top-down regardless of DIB/DDB orientation
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    bool ok = GetDIBits(dc, bmp, 0, static_cast<UINT>(bmp_h), full.data(), &bmi, DIB_RGB_COLORS) != 0;
    if (ok) {
        for (int y = 0; y < sh; ++y) {
            const DWORD *row = &full[static_cast<size_t>(sy0 + y) * bmp_w + sx0];
            std::memcpy(&src_buf[static_cast<size_t>(y) * sw], row, static_cast<size_t>(sw) * sizeof(DWORD));
        }
        dst_buf = src_buf;

        const RECT local_region{
            region_px.left - sx0,
            region_px.top - sy0,
            region_px.right - sx0,
            region_px.bottom - sy0};
        apply_liquid_glass_pixels(src_buf.data(), sw, sh, dst_buf.data(), sw, sh, local_region, dpi, cfg, false);

        const int rx0 = (std::max)(sx0, static_cast<int>(region_px.left));
        const int ry0 = (std::max)(sy0, static_cast<int>(region_px.top));
        const int rx1 = (std::min)(sx1, static_cast<int>(region_px.right));
        const int ry1 = (std::min)(sy1, static_cast<int>(region_px.bottom));
        const int rw = rx1 - rx0;
        const int rh = ry1 - ry0;
        if (rw > 0 && rh > 0) {
            for (int y = ry0; y < ry1; ++y) {
                DWORD *dst_row = &full[static_cast<size_t>(y) * bmp_w + rx0];
                const DWORD *src_row = &dst_buf[static_cast<size_t>(y - sy0) * sw + (rx0 - sx0)];
                std::memcpy(dst_row, src_row, static_cast<size_t>(rw) * sizeof(DWORD));
            }
            ok = SetDIBits(dc, bmp, 0, static_cast<UINT>(bmp_h), full.data(), &bmi, DIB_RGB_COLORS) != 0;
        }
    }

    SelectObject(dc, prev);
    DeleteObject(scratch);
    return ok;
}

void draw_liquid_glass_dressing_d2d(
    ID2D1RenderTarget *target,
    ID2D1SolidColorBrush *brush,
    D2D1_RECT_F region,
    float radius,
    const LiquidGlassConfig &cfg)
{
    if (!target || region.right <= region.left || region.bottom <= region.top)
        return;

    const float w = region.right - region.left;
    const float h = region.bottom - region.top;
    const float r = std::clamp(radius, 0.0f, 0.5f * (std::min)(w, h));
    const D2D1_ROUNDED_RECT rrect = D2D1::RoundedRect(region, r, r);

    ComPtr<ID2D1Factory> factory;
    target->GetFactory(&factory);

    if ((cfg.draw_glare || cfg.bottom_glow_alpha > 0.0f) && factory) {
        ComPtr<ID2D1RoundedRectangleGeometry> clip_geo;
        ComPtr<ID2D1Layer> layer;
        if (SUCCEEDED(factory->CreateRoundedRectangleGeometry(rrect, &clip_geo)) &&
            SUCCEEDED(target->CreateLayer(&layer))) {
            target->PushLayer(D2D1::LayerParameters(region, clip_geo.Get()), layer.Get());

            if (cfg.draw_glare) {
                const D2D1_GRADIENT_STOP stops[3]{
                    {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f)},
                    {0.55f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.05f)},
                    {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)}};
                ComPtr<ID2D1GradientStopCollection> stop_col;
                ComPtr<ID2D1RadialGradientBrush> glare_brush;
                if (SUCCEEDED(target->CreateGradientStopCollection(stops, 3, &stop_col))) {
                    const float cx = region.left + cfg.glare_x * w;
                    const float cy = region.top + cfg.glare_y * h;
                    if (SUCCEEDED(target->CreateRadialGradientBrush(
                            D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy),
                                                                D2D1::Point2F(0.0f, 0.0f),
                                                                160.0f, 160.0f),
                            stop_col.Get(), &glare_brush))) {
                        target->FillRoundedRectangle(rrect, glare_brush.Get());
                    }
                }
            }

            if (cfg.bottom_glow_alpha > 0.0f) {
                const float top_y = (std::max)(region.top, region.bottom - 18.0f);
                const D2D1_GRADIENT_STOP stops[2]{
                    {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)},
                    {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, std::clamp(cfg.bottom_glow_alpha, 0.0f, 1.0f))}};
                ComPtr<ID2D1GradientStopCollection> stop_col;
                ComPtr<ID2D1LinearGradientBrush> sheen_brush;
                if (SUCCEEDED(target->CreateGradientStopCollection(stops, 2, &stop_col)) &&
                    SUCCEEDED(target->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(D2D1::Point2F(region.left, top_y),
                                                            D2D1::Point2F(region.left, region.bottom)),
                        stop_col.Get(), &sheen_brush))) {
                    target->FillRectangle(D2D1::RectF(region.left, top_y, region.right, region.bottom), sheen_brush.Get());
                }
            }

            target->PopLayer();
        }
    }

    const D2D1_RECT_F stroke_rect = D2D1::RectF(
        region.left + 0.5f, region.top + 0.5f,
        region.right - 0.5f, region.bottom - 0.5f);
    if (stroke_rect.right <= stroke_rect.left || stroke_rect.bottom <= stroke_rect.top)
        return;

    const float sr = (std::max)(0.0f, r - 0.5f);
    const D2D1_ROUNDED_RECT stroke_rrect = D2D1::RoundedRect(stroke_rect, sr, sr);

    if (cfg.border_alpha > 0.0f) {
        ComPtr<ID2D1SolidColorBrush> owned_brush;
        ID2D1SolidColorBrush *active_brush = brush;
        D2D1_COLOR_F prev_color{};
        float prev_opacity = 1.0f;
        if (active_brush) {
            prev_color = active_brush->GetColor();
            prev_opacity = active_brush->GetOpacity();
        } else if (SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &owned_brush))) {
            active_brush = owned_brush.Get();
        }
        if (active_brush) {
            active_brush->SetOpacity(1.0f);
            active_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, std::clamp(cfg.border_alpha, 0.0f, 1.0f)));
            target->DrawRoundedRectangle(stroke_rrect, active_brush, 1.0f);
            if (brush) {
                brush->SetColor(prev_color);
                brush->SetOpacity(prev_opacity);
            }
        }
    }

    if (cfg.specular_alpha > 0.0f) {
        const float mid_y = region.top + 0.5f * h;
        const D2D1_GRADIENT_STOP stops[3]{
            {0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, std::clamp(cfg.specular_alpha, 0.0f, 1.0f))},
            {0.45f, D2D1::ColorF(1.0f, 1.0f, 1.0f, std::clamp(cfg.specular_alpha * 0.25f, 0.0f, 1.0f))},
            {1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.0f)}};
        ComPtr<ID2D1GradientStopCollection> stop_col;
        ComPtr<ID2D1LinearGradientBrush> spec_brush;
        if (SUCCEEDED(target->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &stop_col)) &&
            SUCCEEDED(target->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(region.left, region.top),
                                                    D2D1::Point2F(region.left, mid_y)),
                stop_col.Get(), &spec_brush))) {
            target->DrawRoundedRectangle(stroke_rrect, spec_brush.Get(), 1.0f);
        }
    }
}
