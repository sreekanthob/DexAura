#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <string>
#include <vector>

enum class PanelWeight { normal, semibold, bold };

struct PanelLabel {
    std::wstring text;
    Gdiplus::RectF bounds;
    float size;
    Gdiplus::Color color;
    PanelWeight weight;
    Gdiplus::StringAlignment align;
};

using PanelLabels = std::vector<PanelLabel>;

void draw_panel_text(const PanelLabels &labels, Gdiplus::Graphics &fallback,
                     DWORD *pixels, int width, int height, UINT dpi);
void release_panel_text_surface();
void close_panel_text();
