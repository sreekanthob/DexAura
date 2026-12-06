#pragma once
#include <windows.h>
#include <d2d1.h>
#include <vector>

struct LiquidGlassConfig {
    float scale = -112.0f;      // Negative = magnifying bulge along curved rim (per liquid-glass.js)
    float chroma = 6.0f;        // Per-channel RGB displacement stagger for chromatic prism fringe
    float border = 0.07f;       // Neutral distortion-free interior inset (fraction of min side)
    float map_blur = 12.0f;     // Rim curvature softness (DIPs)
    float blur = 3.5f;          // Interior backdrop blur (DIPs)
    float saturate = 1.5f;      // Backdrop saturation multiplier
    float radius = 15.0f;       // Rounded corner radius (DIPs)
    unsigned tint_top = 0x0e0e16;
    float tint_top_alpha = 0.24f;
    unsigned tint_bottom = 0x0e0e16;
    float tint_bottom_alpha = 0.38f;
    bool draw_glare = true;
    float glare_x = 0.25f;      // Normalized cursor-tracked glare origin (0..1)
    float glare_y = 0.15f;
    float border_alpha = 0.20f;
    float specular_alpha = 0.52f;
    float bottom_glow_alpha = 0.07f;
};

class LiquidGlassBackdrop {
public:
    bool ensure_wallpaper_monitor(HMONITOR monitor);
    bool capture_screen_behind(HMONITOR monitor, bool exclude_foreground_if_hidden = true);
    bool sample_region(int screen_x, int screen_y, int width, int height, std::vector<DWORD> &out_bgra) const;
    void invalidate();
    bool ready() const { return !buf.empty() && buf_w > 0 && buf_h > 0; }
    int origin_left() const { return origin_x; }
    int origin_top() const { return origin_y; }
    int width() const { return buf_w; }
    int height() const { return buf_h; }

private:
    std::vector<DWORD> buf;
    int origin_x = 0, origin_y = 0;
    int buf_w = 0, buf_h = 0;
    bool loaded_wallpaper = false;
    bool loaded_capture = false;
    ULONGLONG last_refresh = 0;
};

// Applies full Apple-style liquid glass optical pass (refraction displacement + RGB chromatic fringe
// + blur + saturation boost + vertical smoked glass tint + specular/border/glare dressing)
// onto premultiplied 32bpp BGRA pixel buffer `dst_bgra` sampling from `src_bgra`.
void apply_liquid_glass_pixels(
    const DWORD *src_bgra, int src_w, int src_h,
    DWORD *dst_bgra, int dst_w, int dst_h,
    RECT region_px,
    UINT dpi,
    const LiquidGlassConfig &cfg,
    bool clear_outside_alpha = false);

// Helper that operates in-place on a 32-bit DIB-backed memory HDC inside `region_px`.
bool apply_liquid_glass_dc_region(
    HDC dc, int dc_w, int dc_h,
    RECT region_px, UINT dpi,
    const LiquidGlassConfig &cfg);

// Renders cursor-tracked specular radial glare, perimeter 1px glass edge, top 1px highlight,
// and bottom inner light in Direct2D.
void draw_liquid_glass_dressing_d2d(
    ID2D1RenderTarget *target,
    ID2D1SolidColorBrush *brush,
    D2D1_RECT_F region,
    float radius,
    const LiquidGlassConfig &cfg);
