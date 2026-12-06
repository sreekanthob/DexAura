#include "WaterPanel.h"
#include <algorithm>
#include <cmath>

using namespace Gdiplus;
namespace {
constexpr float pi = 3.14159265f;

void wave(GraphicsPath &edge, GraphicsPath &water, RectF tank, float level, float seconds,
          float impulse_age, float impulse_x, float amplitude, bool front)
{
    PointF points[21];
    const float phase = seconds * (front ? 1.85f : 1.38f) + (front ? .4f : 2.2f);
    for (int i = 0; i < 21; ++i) {
        const float x = static_cast<float>(i) / 20;
        const float shape = .82f * std::sin(x * (front ? 8.3f : 6.5f) + phase) +
                            .24f * std::sin(x * 12.f - phase * 1.3f);
        float ripple = 0;
        if (impulse_age >= 0 && impulse_age < 1.1f) {
            const float reach = std::abs(x - impulse_x) - impulse_age * 1.1f;
            ripple = 4.8f * std::sin(reach * 24) * std::exp(-impulse_age * 4.4f - reach * reach * 25);
        }
        points[i] = {tank.X + x * tank.Width,
            level + (front ? 2.f : -4.f) + shape * amplitude + ripple};
    }
    edge.AddCurve(points, ARRAYSIZE(points), .45f);
    water.AddPath(&edge, FALSE);
    water.AddLine(points[20], PointF(tank.GetRight(), tank.GetBottom() + 1));
    water.AddLine(PointF(tank.GetRight(), tank.GetBottom() + 1), PointF(tank.X, tank.GetBottom() + 1));
    water.CloseFigure();
}
}

Color panel_color(unsigned rgb, BYTE alpha)
{
    return Color(alpha, static_cast<BYTE>(rgb >> 16), static_cast<BYTE>(rgb >> 8), static_cast<BYTE>(rgb));
}

void rounded_panel_path(GraphicsPath &path, RectF bounds, float radius)
{
    const auto diameter = radius * 2;
    path.AddArc(bounds.X, bounds.Y, diameter, diameter, 180, 90);
    path.AddArc(bounds.GetRight() - diameter, bounds.Y, diameter, diameter, 270, 90);
    path.AddArc(bounds.GetRight() - diameter, bounds.GetBottom() - diameter, diameter, diameter, 0, 90);
    path.AddArc(bounds.X, bounds.GetBottom() - diameter, diameter, diameter, 90, 90);
    path.CloseFigure();
}

void panel_gradient(Graphics &g, RectF bounds, float radius, unsigned top, unsigned bottom)
{
    GraphicsPath shape;
    rounded_panel_path(shape, bounds, radius);
    LinearGradientBrush gradient(bounds, panel_color(top), panel_color(bottom), LinearGradientModeVertical);
    g.FillPath(&gradient, &shape);
}

void draw_water(Graphics &g, RectF tank, float radius, double fraction,
                float seconds, float impulse_age, float impulse_x, bool animated, bool at_limit)
{
    if (fraction < 0)
        return;

    const auto &theme = current_theme();
    const bool glass = is_liquid_glass_theme(theme);
    const auto top = at_limit ? 0xff8179 : theme.water_top;
    const auto bottom = at_limit ? 0xe64351 : theme.water_bottom;
    // Keep the heading and counters above the highest crest.
    const float height = 33.f + static_cast<float>((std::min)(fraction, 1.0)) * (tank.Height - 169.f);
    const float level = tank.GetBottom() - height;
    const float amplitude = (std::min)(9.f, height * .28f);
    GraphicsPath clip, back_edge, back, front_edge, front;
    rounded_panel_path(clip, tank, radius);
    const auto saved = g.Save();
    g.SetClip(&clip, CombineModeIntersect);

    wave(back_edge, back, tank, level, seconds, impulse_age, impulse_x, amplitude, false);
    SolidBrush far_water(panel_color(top, static_cast<BYTE>(glass ? 110 : 154)));
    g.FillPath(&far_water, &back);

    wave(front_edge, front, tank, level, seconds, impulse_age, impulse_x, amplitude, true);
    LinearGradientBrush water(PointF(0, level - 14), PointF(0, tank.GetBottom() + 1),
                              panel_color(top, static_cast<BYTE>(glass ? 175 : 255)),
                              panel_color(bottom, static_cast<BYTE>(glass ? 205 : 255)));
    g.FillPath(&water, &front);
    Pen surface(panel_color(0xffffff, static_cast<BYTE>(glass ? 135 : 94)), 1.4f);
    g.DrawPath(&surface, &front_edge);

    if (animated && height > 13) {
        const auto submerged = g.Save();
        g.SetClip(&front, CombineModeIntersect);
        for (int i = 0; i < 6; ++i) {
            const float age = std::fmod(seconds * (.27f + i * .025f) + i * .37f + .19f, 1.f);
            const float x = tank.X + tank.Width * (.14f + .143f * i) + 4 * std::sin(seconds * 1.6f + i);
            const float y = tank.GetBottom() - 4 - age * (height + 3);
            const float size = 1.4f + (i % 3) * .6f + age * .8f;
            const BYTE alpha = static_cast<BYTE>(100 * std::sin(age * pi));
            Pen bubble(panel_color(0xffffff, alpha), .85f);
            g.DrawEllipse(&bubble, RectF(x - size, y - size, size * 2, size * 2));
        }
        g.Restore(submerged);
    }
    g.Restore(saved);
}
