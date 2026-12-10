#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
// The hatch is fixed in window coordinates. Printed rules travel with the page.
inline void gutters(wsnip::Image& frame, int page_top, int screen_top, bool left = true, bool right = true) {
    constexpr int columns = 36, period = 7;
    for (int y = 0; y < frame.height(); ++y) {
        const bool rule = (page_top + y) % 23 <= 1;
        for (int x = 0; x < columns; ++x) {
            const bool stripe = ((x + y + screen_top) % period + period) % period < 2;
            const auto color = 0xffe5e9edu - (stripe ? 0x00212020u : 0) - (rule ? 0x00353535u : 0) - (x < 2 ? 0x00080808u : 0);
            if (left) frame.row(y)[x] = color;
            if (right) frame.row(y)[frame.width() - 1 - x] = color;
        }
    }
}
} // namespace scroll_fixture
