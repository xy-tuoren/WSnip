#pragma once

#include "win/graphics.hpp"

#include <span>

namespace wsnip::win {

struct HdrDisplay {
    HMONITOR monitor{};
    Rect bounds;
    float sdr_white{1.0f};
};

std::vector<HdrDisplay> find_hdr_displays(Rect region);
// All intersections share one deadline. Keep ordinary desktop pixels
// wherever the isolated graphics capture could not replace them in time.
Image capture_screen_on_displays(Rect region, std::span<const HdrDisplay> displays, ULONGLONG deadline);
// Replace this display's intersection with region using a short-lived capture process.
bool capture_hdr_display(const HdrDisplay& display, Rect region, Image& image, ULONGLONG deadline);

} // namespace wsnip::win
