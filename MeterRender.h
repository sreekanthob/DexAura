#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

// Renders the taskbar meter directly using Direct2D + DirectWrite (Segoe UI Variable Text)
// with crisp anti-aliased strokes and legible optional background sparkline.
BOOL render_taskbar_meter(
    DWORD *pixels,
    int width,
    int height,
    UINT dpi,
    const WCHAR *upload_text,
    const WCHAR *download_text,
    COLORREF text_rgb,
    unsigned font_weight_mode, // 0=Regular(400), 1=Medium(500), 2=Semibold(600)
    unsigned font_size,
    BOOL show_graph,
    const double *up_samples,
    const double *down_samples,
    unsigned sample_count,
    BOOL light_theme,
    BOOL glass_pill,
    BOOL floating_background);

void release_taskbar_meter_renderer(void);

#ifdef __cplusplus
}
#endif
