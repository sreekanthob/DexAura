#pragma once
#include <memory>
#include <vector>
#include "LiveApps.h"

inline constexpr UINT report_icons_ready = WM_APP + 20;

struct ReportIconPixels {
    std::wstring key;
    std::vector<BYTE> pixels;
    unsigned edge = 0;
    bool dark = false;
};

class ReportIconLoader {
public:
    explicit ReportIconLoader(HWND window);
    bool load(std::vector<AppUsage> apps, unsigned edge);
    bool busy() const;
    std::vector<ReportIconPixels> take(WPARAM sender);

private:
    struct State;
    std::shared_ptr<State> state;
};
