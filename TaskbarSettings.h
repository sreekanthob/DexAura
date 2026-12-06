#pragma once
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

void taskbar_update(BOOL explorer_changed);
void taskbar_material_environment_changed(void);
void taskbar_stop(void);
BOOL taskbar_uses_light_ink_background(BOOL system_light);

#ifdef __cplusplus
}

enum TaskbarAccentMode {
    TB_MODE_NORMAL, TB_MODE_CLEAR, TB_MODE_BLUR, TB_MODE_ACRYLIC, TB_MODE_OPAQUE,
    TB_MODE_LIQUID_GLASS
};

enum TaskbarScope {
    TB_SCOPE_ALL, TB_SCOPE_DESKTOP, TB_SCOPE_VISIBLE, TB_SCOPE_MAXIMIZED, TB_SCOPE_START, TB_SCOPE_SEARCH
};

struct TaskbarConfig {
    int scope = TB_SCOPE_ALL;
    int mode = TB_MODE_NORMAL;
    unsigned color_rgb = 0x101624;
    unsigned alpha = 0x55;
    float blur_radius = 12.0f;
    bool show_line = false;
    bool show_peek = false;
    int alignment = 1;
    bool auto_hide = false;
    int search_mode = 1;
    bool show_task_view = true;
    bool show_widgets = false;
};

enum class TaskbarApply { applied, appearance_pending, appearance_unavailable, appearance_conflict, failed };

bool taskbar_appearance_supported();
bool taskbar_appearance_conflict();
bool taskbar_load_config(TaskbarConfig &config);
TaskbarApply taskbar_apply_config(const TaskbarConfig &config, bool &widgets_in_settings);
bool taskbar_restore_settings(TaskbarConfig &config);
void settings_open_taskbar_manager(HWND owner);
#endif
