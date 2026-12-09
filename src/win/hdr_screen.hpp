#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

struct HdrDisplay {
    HMONITOR monitor{};
    Rect bounds;
    float sdr_white{1.0f};
};

std::vector<HdrDisplay> find_hdr_displays(Rect region);
bool capture_hdr_display(const HdrDisplay& display, Rect region, Image& image, ULONGLONG deadline);

} // namespace wsnip::win
