#pragma once
#include <windows.h>
#include <memory>
#include <vector>
#include "LiquidGlass.h"

struct DesktopGlassFrame {
    int width = 0, height = 0;
    std::vector<DWORD> pixels;
};

class DesktopGlass {
public:
    explicit DesktopGlass(HWND target);
    ~DesktopGlass();
    DesktopGlass(const DesktopGlass &) = delete;
    DesktopGlass &operator=(const DesktopGlass &) = delete;
    bool live() const;
    void request(const RECT &area, UINT dpi, const LiquidGlassConfig &config);
    bool take(DesktopGlassFrame &frame);

private:
    struct State;
    std::unique_ptr<State> state;
};

constexpr UINT desktop_glass_ready = WM_APP + 22;
