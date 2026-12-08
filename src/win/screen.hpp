#pragma once

#include "win/graphics.hpp"

#include <vector>

namespace wsnip::win {

struct WindowCandidate {
    HWND window{};
    Rect bounds;
};

Rect desktop_bounds();
Rect monitor_bounds(Point screen);
Rect work_area(Point screen);
int monitor_dpi(Point screen);
Image capture_screen(Rect screen);
std::vector<WindowCandidate> capture_candidates(Rect screen);
void set_excluded_from_capture(HWND hwnd);

} // namespace wsnip::win
