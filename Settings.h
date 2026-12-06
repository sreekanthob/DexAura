#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void settings_load(void);
enum { THEME_LIGHT, THEME_DARK, THEME_LIQUID_GLASS, THEME_FIRST_VARIANT,
       THEME_FIRST_DARK_VARIANT = THEME_FIRST_VARIANT + 10 };
enum { SPEED_BYTES, SPEED_BITS };
unsigned settings_speed_units(void);
BOOL settings_edit_speed_units(HWND owner);
BOOL settings_set_speed_units(unsigned unit);
void settings_format_speed(WCHAR *text, size_t capacity, double bytes_per_second);
BOOL settings_theme_is_dark(void);
unsigned settings_theme(void);
BOOL settings_set_theme(unsigned index);
BOOL settings_theme_automatic(void);
BOOL settings_toggle_theme_automatic(void);
BOOL settings_graph_visible(void);
BOOL settings_toggle_graph(void);
ULONGLONG settings_daily_limit(void);
BOOL settings_edit_daily_limit(HWND owner, ULONGLONG current_limit);
BOOL settings_starts_at_sign_in(void);
BOOL settings_toggle_startup(void);
typedef struct { DWORD mode; LONG x, y; } MeterPlacement;
enum { METER_LEFT, METER_MOVABLE, METER_PINNED, METER_RIGHT };
enum { METER_WEIGHT_REGULAR = 0, METER_WEIGHT_MEDIUM = 1, METER_WEIGHT_SEMIBOLD = 2 };
MeterPlacement settings_meter_placement(void);
BOOL settings_set_meter_placement(MeterPlacement placement);
enum { METER_FONT_MIN = 10, METER_FONT_DEFAULT = 12, METER_FONT_MAX = 16 };
unsigned settings_meter_font_size(void);
BOOL settings_set_meter_font_size(unsigned size);
BOOL settings_animations(void);
BOOL settings_toggle_animations(void);
unsigned settings_refresh_seconds(void);
BOOL settings_set_refresh_seconds(unsigned seconds);
unsigned settings_meter_font_weight(void);
BOOL settings_set_meter_font_weight(unsigned weight);
void settings_open_taskbar_manager(HWND owner);

#ifdef __cplusplus
}

void settings_style_dialog(HWND dialog);
void settings_style_calendar(HWND calendar);
INT_PTR settings_dialog_colors(UINT message, WPARAM wparam, LPARAM lparam);
#endif
