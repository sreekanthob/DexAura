#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <objidl.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cwchar>
#include <vector>
#include "PanelText.h"
#include "MeterRender.h"

namespace {
using Microsoft::WRL::ComPtr;
using namespace Gdiplus;

ComPtr<IDWriteFactory> text_factory;
ComPtr<IWICImagingFactory> imaging_factory;
ComPtr<ID2D1Factory> drawing_factory;
ComPtr<ID2D1RenderTarget> target;
ComPtr<ID2D1SolidColorBrush> brush;
ComPtr<IWICBitmap> surface;
PanelLabels rendered;
UINT surface_dpi;
int surface_width, surface_height;
const wchar_t *family = L"Segoe UI";
bool meter_com_initialized;

ComPtr<IWICBitmap> meter_surface;
ComPtr<ID2D1RenderTarget> meter_target;
ComPtr<ID2D1SolidColorBrush> meter_brush;
ComPtr<ID2D1StrokeStyle> meter_stroke;
ComPtr<IDWriteTextFormat> meter_formats[3];
unsigned meter_format_size;
ComPtr<IDWriteTypography> meter_tnum;
ComPtr<IDWriteInlineObject> meter_ellipsis;
int meter_width, meter_height;
UINT meter_dpi;

bool setup_factories()
{
    if (!text_factory) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown **>(text_factory.GetAddressOf()))))
            return false;
        ComPtr<IDWriteFontCollection> fonts;
        UINT32 index;
        BOOL found = FALSE;
        if (SUCCEEDED(text_factory->GetSystemFontCollection(&fonts)) &&
            SUCCEEDED(fonts->FindFamilyName(L"Segoe UI Variable Text", &index, &found)) && found)
            family = L"Segoe UI Variable Text";
    }
    if (!imaging_factory) {
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging_factory));
        if (hr == CO_E_NOTINITIALIZED) {
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
                meter_com_initialized = true;
                hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                      CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging_factory));
            }
        }
        if (FAILED(hr))
            return false;
    }
    return drawing_factory || SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                                          drawing_factory.GetAddressOf()));
}

bool setup_surface(int width, int height, UINT dpi)
{
    if (target && brush && width == surface_width && height == surface_height && dpi == surface_dpi)
        return true;
    release_panel_text_surface();
    if (!setup_factories() ||
        FAILED(imaging_factory->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA,
                                             WICBitmapCacheOnLoad, &surface)))
        return false;
    auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi), static_cast<float>(dpi));
    if (FAILED(drawing_factory->CreateWicBitmapRenderTarget(surface.Get(), &properties, &target)) ||
        FAILED(target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &brush)))
        return false;
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    surface_width = width;
    surface_height = height;
    surface_dpi = dpi;
    return true;
}

bool changed(const PanelLabels &labels)
{
    if (labels.size() != rendered.size())
        return true;
    for (size_t index = 0; index < labels.size(); ++index) {
        const auto &next = labels[index], &old = rendered[index];
        if (next.text != old.text || next.size != old.size || next.weight != old.weight ||
            next.color.GetValue() != old.color.GetValue() || next.align != old.align ||
            next.bounds.X != old.bounds.X || next.bounds.Y != old.bounds.Y ||
            next.bounds.Width != old.bounds.Width || next.bounds.Height != old.bounds.Height)
            return true;
    }
    return false;
}

bool draw_label(const PanelLabel &label)
{
    ComPtr<IDWriteTextFormat> format;
    ComPtr<IDWriteTextLayout> layout;
    const auto weight = label.weight == PanelWeight::bold ? DWRITE_FONT_WEIGHT_BOLD :
        label.weight == PanelWeight::semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (FAILED(text_factory->CreateTextFormat(family, nullptr, weight,
                      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, label.size, L"en-US", &format)) ||
        FAILED(text_factory->CreateTextLayout(label.text.c_str(), static_cast<UINT32>(label.text.size()),
                      format.Get(), label.bounds.Width, label.bounds.Height, &layout)))
        return false;
    layout->SetTextAlignment(label.align == StringAlignmentCenter ? DWRITE_TEXT_ALIGNMENT_CENTER :
        label.align == StringAlignmentFar ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(text_factory->CreateEllipsisTrimmingSign(format.Get(), &ellipsis))) {
        const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trim, ellipsis.Get());
    }
    brush->SetColor(D2D1::ColorF(label.color.GetValue() & 0xffffff, label.color.GetAlpha() / 255.f));
    target->DrawTextLayout(D2D1::Point2F(label.bounds.X, label.bounds.Y), layout.Get(), brush.Get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    return true;
}

bool render_labels(const PanelLabels &labels)
{
    if (!changed(labels))
        return true;
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0.f));
    bool complete = true;
    for (const auto &label : labels)
        complete = draw_label(label) && complete;
    const auto result = target->EndDraw();
    if (FAILED(result)) {
        release_panel_text_surface();
        return false;
    }
    if (complete)
        rendered = labels;
    else
        rendered.clear();
    return complete;
}

bool composite_labels(DWORD *pixels, int width, int height)
{
    WICRect area{0, 0, width, height};
    ComPtr<IWICBitmapLock> lock;
    UINT bytes, stride;
    BYTE *buffer;
    if (FAILED(surface->Lock(&area, WICBitmapLockRead, &lock)) ||
        FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bytes, &buffer)) ||
        stride < static_cast<UINT>(width) * 4 ||
        bytes < static_cast<UINT>(height - 1) * stride + static_cast<UINT>(width) * 4)
        return false;
    // Keep the text and glass in one premultiplied image for the layered window.
    for (int y = 0; y < height; ++y) {
        auto *output = reinterpret_cast<BYTE *>(pixels + y * width);
        const auto *source = buffer + y * stride;
        for (int x = 0; x < width; ++x, output += 4, source += 4) {
            const unsigned opacity = source[3];
            if (opacity) {
                for (int channel = 0; channel < 4; ++channel)
                    output[channel] = static_cast<BYTE>(source[channel] +
                                      (output[channel] * (255 - opacity) + 127) / 255);
            }
        }
    }
    return true;
}

D2D1_COLOR_F color_rgb(unsigned rgb, float alpha = 1.0f)
{
    return D2D1::ColorF(rgb & 0xffffffu, alpha);
}

D2D1_COLOR_F color_ref(COLORREF rgb, float alpha = 1.0f)
{
    return D2D1::ColorF(
        static_cast<float>(GetRValue(rgb)) / 255.0f,
        static_cast<float>(GetGValue(rgb)) / 255.0f,
        static_cast<float>(GetBValue(rgb)) / 255.0f,
        alpha);
}

bool setup_meter_surface(int width, int height, UINT dpi)
{
    if (meter_target && meter_brush && meter_stroke &&
        width == meter_width && height == meter_height && dpi == meter_dpi)
        return true;
    release_taskbar_meter_renderer();
    if (!setup_factories())
        return false;
    if (FAILED(imaging_factory->CreateBitmap(static_cast<UINT>(width), static_cast<UINT>(height),
                                             GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                             &meter_surface)))
        return false;
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi), static_cast<float>(dpi));
    if (FAILED(drawing_factory->CreateWicBitmapRenderTarget(meter_surface.Get(), &props, &meter_target)) ||
        FAILED(meter_target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &meter_brush))) {
        release_taskbar_meter_renderer();
        return false;
    }
    const auto stroke_props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND,
        10.0f,
        D2D1_DASH_STYLE_SOLID,
        0.0f);
    if (FAILED(drawing_factory->CreateStrokeStyle(&stroke_props, nullptr, 0, &meter_stroke))) {
        release_taskbar_meter_renderer();
        return false;
    }
    meter_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    meter_target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (!meter_tnum && SUCCEEDED(text_factory->CreateTypography(&meter_tnum))) {
        const DWRITE_FONT_FEATURE feature{DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1};
        meter_tnum->AddFontFeature(feature);
    }
    meter_width = width;
    meter_height = height;
    meter_dpi = dpi;
    return true;
}

IDWriteTextFormat *meter_text_format(unsigned weight_mode, unsigned size)
{
    if (meter_format_size != size) {
        for (auto &format : meter_formats)
            format.Reset();
        meter_ellipsis.Reset();
        meter_format_size = size;
    }
    const unsigned idx = weight_mode <= 2u ? weight_mode : 1u;
    if (!meter_formats[idx]) {
        static constexpr DWRITE_FONT_WEIGHT weights[3] = {
            DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_WEIGHT_MEDIUM,
            DWRITE_FONT_WEIGHT_SEMI_BOLD
        };
        if (FAILED(text_factory->CreateTextFormat(
                family, nullptr, weights[idx], DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(size), L"en-US", &meter_formats[idx])))
            return nullptr;
    }
    if (!meter_ellipsis && meter_formats[idx])
        text_factory->CreateEllipsisTrimmingSign(meter_formats[idx].Get(), &meter_ellipsis);
    return meter_formats[idx].Get();
}

ComPtr<ID2D1PathGeometry> create_sparkline_geometry(const std::vector<D2D1_POINT_2F> &pts,
                                                    float graph_left, float graph_right,
                                                    float baseline, bool filled)
{
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (pts.size() < 2 || FAILED(drawing_factory->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink)))
        return nullptr;
    sink->BeginFigure(pts[0], filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    if (pts.size() == 2) {
        sink->AddLine(pts[1]);
    } else {
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            const D2D1_POINT_2F mid{
                (pts[i].x + pts[i + 1].x) * 0.5f,
                (pts[i].y + pts[i + 1].y) * 0.5f
            };
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pts[i], mid));
        }
        sink->AddLine(pts.back());
    }
    if (filled) {
        sink->AddLine(D2D1::Point2F(graph_right, baseline));
        sink->AddLine(D2D1::Point2F(graph_left, baseline));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    } else {
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
    }
    if (FAILED(sink->Close()))
        return nullptr;
    return geo;
}

void draw_meter_sparkline(const double *samples, unsigned sample_count,
                          float graph_left, float graph_right,
                          float row_top, float row_height,
                          unsigned series_rgb, BOOL light_theme)
{
    if (!samples || sample_count < 2u || graph_right <= graph_left)
        return;
    double peak = 1024.0;
    for (unsigned i = 0; i < sample_count; ++i) {
        if (samples[i] > peak)
            peak = samples[i];
    }
    const float baseline = row_top + row_height - 1.5f;
    const float max_span = (std::max)(2.0f, row_height - 4.0f);
    std::vector<D2D1_POINT_2F> pts(sample_count);
    const float span_x = graph_right - graph_left;
    const float denom = static_cast<float>(sample_count - 1u);
    for (unsigned i = 0; i < sample_count; ++i) {
        const float x = graph_left + span_x * (static_cast<float>(i) / denom);
        const double ratio = (std::clamp)(samples[i] / peak, 0.0, 1.0);
        const float y = baseline - static_cast<float>(ratio) * max_span;
        pts[i] = D2D1::Point2F(x, y);
    }
    if (const auto fill_geo = create_sparkline_geometry(pts, graph_left, graph_right, baseline, true)) {
        meter_brush->SetColor(color_rgb(series_rgb, light_theme ? 0.14f : 0.18f));
        meter_target->FillGeometry(fill_geo.Get(), meter_brush.Get());
    }
    if (const auto line_geo = create_sparkline_geometry(pts, graph_left, graph_right, baseline, false)) {
        meter_brush->SetColor(color_rgb(series_rgb, 0.45f));
        meter_target->DrawGeometry(line_geo.Get(), meter_brush.Get(), 1.1f, meter_stroke.Get());
    }
}

void draw_meter_arrow(float cx, float cy, bool up, unsigned rgb, float alpha)
{
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(drawing_factory->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink)))
        return;
    const float dir = up ? -1.0f : 1.0f;
    const float tip_y = cy + dir * 3.8f;
    const float base_y = cy - dir * 3.8f;
    const float wing_y = tip_y - dir * 2.9f;
    sink->BeginFigure(D2D1::Point2F(cx, base_y), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(cx, tip_y));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->BeginFigure(D2D1::Point2F(cx - 2.9f, wing_y), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(cx, tip_y));
    sink->AddLine(D2D1::Point2F(cx + 2.9f, wing_y));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (SUCCEEDED(sink->Close())) {
        meter_brush->SetColor(color_rgb(rgb, alpha));
        meter_target->DrawGeometry(geo.Get(), meter_brush.Get(), 1.35f, meter_stroke.Get());
    }
}
} // namespace

void draw_panel_text(const PanelLabels &labels, Graphics &fallback,
                     DWORD *pixels, int width, int height, UINT dpi)
{
    if (setup_surface(width, height, dpi) && render_labels(labels) && composite_labels(pixels, width, height))
        return;
    fallback.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    FontFamily family_fallback(L"Segoe UI");
    for (const auto &label : labels) {
        Font font(&family_fallback, label.size,
                  label.weight == PanelWeight::normal ? FontStyleRegular : FontStyleBold, UnitPixel);
        StringFormat format;
        format.SetAlignment(label.align);
        format.SetLineAlignment(StringAlignmentCenter);
        format.SetFormatFlags(StringFormatFlagsNoWrap);
        format.SetTrimming(StringTrimmingEllipsisCharacter);
        SolidBrush ink(label.color);
        fallback.DrawString(label.text.c_str(), -1, &font, label.bounds, &format, &ink);
    }
    fallback.Flush(FlushIntentionSync);
}

void release_panel_text_surface()
{
    rendered.clear();
    brush.Reset();
    target.Reset();
    surface.Reset();
}

void close_panel_text()
{
    release_panel_text_surface();
    release_taskbar_meter_renderer();
    drawing_factory.Reset();
    imaging_factory.Reset();
    text_factory.Reset();
    if (meter_com_initialized) {
        CoUninitialize();
        meter_com_initialized = false;
    }
}

BOOL render_taskbar_meter(
    DWORD *pixels,
    int width,
    int height,
    UINT dpi,
    const WCHAR *upload_text,
    const WCHAR *download_text,
    COLORREF text_rgb,
    unsigned font_weight_mode,
    unsigned font_size,
    BOOL show_graph,
    const double *up_samples,
    const double *down_samples,
    unsigned sample_count,
    BOOL light_theme,
    BOOL glass_pill,
    BOOL floating_background)
{
    if (!pixels || width <= 0 || height <= 0 || !dpi)
        return FALSE;
    if (!setup_meter_surface(width, height, dpi))
        return FALSE;

    IDWriteTextFormat *format = meter_text_format(font_weight_mode, font_size);
    if (!format)
        return FALSE;

    const float width_dip = static_cast<float>(width) * 96.0f / static_cast<float>(dpi);
    const float height_dip = static_cast<float>(height) * 96.0f / static_cast<float>(dpi);
    const float row_height = height_dip * 0.5f;
    const float padding_dip = 5.0f;
    const float arrow_cx = padding_dip + 5.5f;
    const float text_left = padding_dip + 15.5f;
    const float graph_right = (std::max)(text_left + 1.0f, width_dip - padding_dip);
    const float text_width = graph_right - text_left;

    const unsigned up_rgb = light_theme ? 0xce4836u : 0xff8e7au;
    const unsigned down_rgb = light_theme ? 0x126cd4u : 0x72c4ffu;

    meter_target->BeginDraw();
    meter_target->Clear(D2D1::ColorF(0, 0.0f));

    ComPtr<ID2D1RoundedRectangleGeometry> pill_clip;
    bool clipped = false;
    if (glass_pill || floating_background) {
        const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
            D2D1::RectF(0.5f, 0.5f, width_dip - 0.5f, height_dip - 0.5f),
            8.0f, 8.0f);
        meter_brush->SetColor(light_theme
            ? D2D1::ColorF(1.0f, 1.0f, 1.0f, floating_background ? 0.94f : 0.14f)
            : D2D1::ColorF(14.0f / 255.0f, 16.0f / 255.0f, 26.0f / 255.0f, floating_background ? 0.92f : 0.28f));
        meter_target->FillRoundedRectangle(&pill, meter_brush.Get());
        meter_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f));
        meter_target->DrawRoundedRectangle(&pill, meter_brush.Get(), 1.0f);
        if (show_graph && SUCCEEDED(drawing_factory->CreateRoundedRectangleGeometry(pill, &pill_clip))) {
            meter_target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), pill_clip.Get()), nullptr);
            clipped = true;
        }
    }

    if (show_graph) {
        draw_meter_sparkline(up_samples, sample_count, text_left, graph_right,
                             0.0f, row_height, up_rgb, light_theme);
        draw_meter_sparkline(down_samples, sample_count, text_left, graph_right,
                             row_height, row_height, down_rgb, light_theme);
    }

    if (clipped)
        meter_target->PopLayer();

    draw_meter_arrow(arrow_cx, row_height * 0.5f, true, up_rgb, 0.95f);
    draw_meter_arrow(arrow_cx, row_height * 1.5f, false, down_rgb, 0.95f);

    const WCHAR *lines[2] = {
        upload_text ? upload_text : L"",
        download_text ? download_text : L""
    };
    for (int row = 0; row < 2; ++row) {
        const UINT32 len = static_cast<UINT32>(wcslen(lines[row]));
        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(text_factory->CreateTextLayout(lines[row], len, format, text_width, row_height, &layout)))
            continue;
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (meter_tnum && len > 0)
            layout->SetTypography(meter_tnum.Get(), {0, len});
        if (len > 0) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics)) && metrics.widthIncludingTrailingWhitespace > text_width)
                layout->SetFontSize((std::max)(8.5f, (text_width - 1.f) * format->GetFontSize() /
                                              metrics.widthIncludingTrailingWhitespace), {0, len});
        }
        if (meter_ellipsis) {
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trim, meter_ellipsis.Get());
        }
        const float origin_y = static_cast<float>(row) * row_height;
        if (show_graph) {
            const unsigned halo_rgb = light_theme ? 0xf3f6fau : 0x121620u;
            meter_brush->SetColor(color_rgb(halo_rgb, 0.45f));
            static constexpr float offsets[4][2] = {
                {-0.8f, 0.0f}, {0.8f, 0.0f}, {0.0f, -0.8f}, {0.0f, 0.8f}
            };
            for (const auto &off : offsets) {
                meter_target->DrawTextLayout(
                    D2D1::Point2F(text_left + off[0], origin_y + off[1]),
                    layout.Get(), meter_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            }
        }
        meter_brush->SetColor(color_ref(text_rgb, 1.0f));
        meter_target->DrawTextLayout(
            D2D1::Point2F(text_left, origin_y),
            layout.Get(), meter_brush.Get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
    }

    if (FAILED(meter_target->EndDraw())) {
        release_taskbar_meter_renderer();
        return FALSE;
    }

    const WICRect copy_rc{0, 0, width, height};
    const UINT stride = static_cast<UINT>(width) * 4u;
    const UINT bytes = stride * static_cast<UINT>(height);
    if (FAILED(meter_surface->CopyPixels(&copy_rc, stride, bytes, reinterpret_cast<BYTE *>(pixels))))
        return FALSE;

    const int count = width * height;
    for (int i = 0; i < count; ++i) {
        if ((pixels[i] & 0xff000000u) == 0u)
            pixels[i] = 0x01000000u;
    }
    return TRUE;
}

void release_taskbar_meter_renderer(void)
{
    for (auto &fmt : meter_formats)
        fmt.Reset();
    meter_ellipsis.Reset();
    meter_tnum.Reset();
    meter_stroke.Reset();
    meter_brush.Reset();
    meter_target.Reset();
    meter_surface.Reset();
    meter_width = 0;
    meter_height = 0;
    meter_dpi = 0;
}
