#pragma once
#include <windows.h>
#include <vector>

struct TaskbarGlassMaterial {
    HWND bar;
    unsigned rgb, alpha;
};

// A click-through optical edge. Explorer supplies the live blurred taskbar surface.
void set_taskbar_glass(std::vector<TaskbarGlassMaterial> styles);
void stop_taskbar_glass();
