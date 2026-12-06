#pragma once

#include <cwchar>
#include "Settings.h"

struct Theme {
    const wchar_t *name;
    unsigned canvas_top, canvas_bottom;
    unsigned hero_top, hero_bottom, hero_badge;
    unsigned water_top, water_bottom;
    unsigned ink, muted, accent;
    unsigned surface_top, surface_bottom, border;
    unsigned control, control_hover;
    unsigned download, upload, measured, estimated;
};

constexpr unsigned blend_rgb(unsigned first, unsigned second, unsigned percent)
{
    unsigned color = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const unsigned a = (first >> shift) & 255, b = (second >> shift) & 255;
        color |= ((a * (100 - percent) + b * percent) / 100) << shift;
    }
    return color;
}

constexpr Theme light_palette(const wchar_t *name, unsigned tint, unsigned accent, unsigned water)
{
    return {name, blend_rgb(0xffffff, tint, 18), blend_rgb(0xffffff, tint, 44),
            blend_rgb(0xffffff, tint, 29), tint, blend_rgb(accent, 0x101725, 24),
            blend_rgb(water, 0xffffff, 32), water, 0x1b2635, 0x4b586c, accent,
            0xffffff, blend_rgb(0xffffff, tint, 16), blend_rgb(0xffffff, tint, 65),
            blend_rgb(0xffffff, tint, 48), blend_rgb(0xffffff, tint, 73),
            accent, 0xbc7418, 0x685ab0, 0xb5acd9};
}

constexpr Theme dark_palette(const wchar_t *name, unsigned tint, unsigned accent, unsigned water)
{
    return {name, blend_rgb(0x0c0f17, tint, 38), blend_rgb(0x121521, tint, 74),
            blend_rgb(0x242c3c, tint, 47), blend_rgb(0x323c50, tint, 59),
            blend_rgb(tint, 0x0a0d14, 55), blend_rgb(water, 0xffffff, 28), water,
            0xf3f6fc, 0xb5c1d5, accent, blend_rgb(0x1a2030, tint, 39),
            blend_rgb(0x151c2a, tint, 43), blend_rgb(tint, 0xa2b1ce, 35),
            blend_rgb(0x293347, tint, 53), blend_rgb(0x404c64, tint, 51),
            accent, 0xf3b970, 0xbaafff, 0x756a9f};
}

inline constexpr Theme themes[]{
    light_palette(L"Light", 0xdbe4ef, 0x2458a6, 0x6daaff),
    dark_palette(L"Dark", 0x1a2332, 0xa6c8ff, 0x62a8f4),
    {L"Liquid Glass", 0x10131e, 0x0a0d16, 0x1a2030, 0x121624, 0x3667c8, 0x66b8ff, 0x347cf2,
     0xf5f5f7, 0xc2cbd9, 0x6cb4ff, 0x171c2b, 0x101420, 0x566482, 0x283147, 0x384461,
     0x6cb4ff, 0xf2959d, 0x92b8ff, 0xa8b2e6},

    {L"Mint", 0xf4fbf4, 0xe4f5e6, 0xe0f8d8, 0xaee7c5, 0x245a41, 0x79edaa, 0x31ce72,
     0x142e29, 0x3d5b53, 0x00685b, 0xffffff, 0xf4fbf8, 0xc9e6dc, 0xdaf1e9, 0xc5e8db,
     0x007f72, 0xdf9b24, 0x605cb0, 0xaaa1d6},
    {L"Sky", 0xf1f7ff, 0xdceafe, 0xe6f2ff, 0xb9dcfb, 0x31598e, 0x8eeafa, 0x49b9ef,
     0x182d4c, 0x435875, 0x244ea2, 0xffffff, 0xf4f8ff, 0xcddff7, 0xdfeafe, 0xccdef8,
     0x315cbb, 0x4db8c6, 0x7660ac, 0xb8a8d6},
    {L"Lilac", 0xf9f2ff, 0xecdef9, 0xf5e8ff, 0xdcc5f3, 0x6d4a85, 0xecc9ff, 0xbb88ea,
     0x382346, 0x624b6b, 0x6b3386, 0xffffff, 0xfaf5fd, 0xe4d4ef, 0xf0e2f8, 0xe8d3f3,
     0x8546a0, 0xd978a9, 0x5269a3, 0xa2b0d6},
    {L"Peach", 0xfff6ef, 0xf8e1d1, 0xffeddc, 0xffd6b8, 0x8b523c, 0xffdd91, 0xffa366,
     0x44281f, 0x664a40, 0x943f26, 0xfffdfa, 0xfff6ef, 0xefd8c9, 0xfae4d6, 0xf4d3bf,
     0xb44c32, 0xe1a23c, 0x597b73, 0xa0b9ad},
    light_palette(L"Pearl", 0xd5ddea, 0x40597b, 0x9bb4dc),
    light_palette(L"Sage", 0xc3d6a8, 0x48632e, 0x9bc675),
    light_palette(L"Rose", 0xf1c5d4, 0x903458, 0xe783a8),
    light_palette(L"Sand", 0xe8d1ab, 0x79471d, 0xe6ad60),
    light_palette(L"Lagoon", 0xb3e4e3, 0x12646a, 0x4ac6c7),
    light_palette(L"Periwinkle", 0xc9cef4, 0x474d9a, 0x9696e8),
    dark_palette(L"Midnight", 0x162449, 0x9cbbff, 0x62a8f4),
    dark_palette(L"Graphite", 0x31373c, 0xd0e1f2, 0x9ea8be),
    dark_palette(L"Forest", 0x15392b, 0x91dfb4, 0x62d998),
    dark_palette(L"Plum", 0x3b244a, 0xe4b3f2, 0xd799eb),
    dark_palette(L"Ember", 0x462923, 0xffc4a5, 0xf28c68),
    dark_palette(L"Deep Teal", 0x143641, 0x8fdee7, 0x4bc8d8),
};

inline constexpr unsigned theme_count = sizeof(themes) / sizeof(themes[0]);

inline const Theme &current_theme()
{
    return themes[settings_theme()];
}

inline bool is_liquid_glass_theme(const Theme &theme = current_theme())
{
    return wcscmp(theme.name, L"Liquid Glass") == 0;
}

inline bool is_dark_theme(const Theme &theme = current_theme())
{
    const unsigned r = (theme.canvas_top >> 16) & 0xff;
    const unsigned g = (theme.canvas_top >> 8) & 0xff;
    const unsigned b = theme.canvas_top & 0xff;
    return (54 * r + 183 * g + 19 * b) < 128 * 256;
}
