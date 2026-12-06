#pragma once
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include "Theme.h"

Gdiplus::Color panel_color(unsigned rgb, BYTE alpha = 255);
void rounded_panel_path(Gdiplus::GraphicsPath &path, Gdiplus::RectF bounds, float radius);
void panel_gradient(Gdiplus::Graphics &canvas, Gdiplus::RectF bounds, float radius,
                    unsigned top, unsigned bottom);
void draw_water(Gdiplus::Graphics &canvas, Gdiplus::RectF tank, float radius,
                double fraction, float seconds, float impulse_age, float impulse_x, bool animated, bool at_limit);
