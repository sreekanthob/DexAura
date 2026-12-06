#pragma once
#include <windows.h>
#include <vector>

struct TaskbarMaterial {
    HWND bar;
    int mode;
    unsigned rgb, alpha;

    bool operator==(const TaskbarMaterial &other) const
    {
        return bar == other.bar && mode == other.mode && rgb == other.rgb && alpha == other.alpha;
    }
};

enum class ModernTaskbarState { idle, pending, applied, failed };

bool modern_taskbar_available();
ModernTaskbarState modern_taskbar_state();
bool modern_taskbar_show(HWND primary, std::vector<TaskbarMaterial> materials, bool force);
void modern_taskbar_reset(bool restore);
void modern_taskbar_shutdown(bool restore);
