#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
inline wsnip::Image article(int width, int height, unsigned seed) {
    wsnip::Image page(width, height, 0xfff7f4e8);
    for (int y = 0; y < height; ++y) {
        if (y % 17 < 3 || y % 17 >= 12) continue;
        for (int x = 7; x < width - 12; ++x) {
            const unsigned bits = (seed + y / 17 * 257 + x / 8 * 919) * 2654435761u;
            if ((bits >> (x % 8 + 3)) & 1u) page.row(y)[x] = 0xff373a40 + (bits >> 27);
        }
    }
    return page;
}
} // namespace scroll_fixture
