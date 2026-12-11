#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
// The two selected strips share a short repeated row group. Independently
// changing bars obstruct the opposite end of the expanded capture.
struct EdgeFlingPage {
    static constexpr int width = 320, height = 560, jump = 200;
    const wsnip::Rect selection;

    explicit EdgeFlingPage(bool near_bottom)
        : selection{0, near_bottom ? 440 : 40, width, near_bottom ? 520 : 120},
          bar_top_(near_bottom ? 0 : height - bar_height) {
        for (int y = 0; y < page_.height(); ++y)
            for (int x = 0; x < width; ++x) page_.row(y)[x] = gray((x / 3 + y * 19) ^ (y * y >> 4));
        constexpr int repeat_rows = 16;
        for (int y = 0; y < repeat_rows; ++y) {
            std::copy_n(page_.row(selection.bottom - repeat_rows + y), width, page_.row(selection.top + jump + y));
        }
    }

    wsnip::Image frame(int offset) const {
        auto image = page_.crop({0, offset, width, offset + height});
        for (int y = 0; y < bar_height; ++y)
            for (int x = 0; x < width; ++x)
                image.row(bar_top_ + y)[x] = gray(offset == 0 ? x / 5 + y * 7 : (x * 3) ^ (y * 11));
        return image;
    }

    wsnip::Image expected() const {
        return page_.crop({0, selection.top, width, selection.bottom + jump});
    }

private:
    static constexpr int bar_height = 60;
    static uint32_t gray(int value) { return 0xff000000u | (value & 255u) * 0x010101u; }
    wsnip::Image page_{width, 1200};
    int bar_top_;
};
} // namespace scroll_fixture
