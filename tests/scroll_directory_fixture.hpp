#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
// Draw fixed navigation at screen coordinates. The expected export uses the same
// printed article and only the labels that lay inside the original selection.
inline void directories(wsnip::Image& frame, bool left, bool right, int label_top, int label_height, int screen_top,
                        bool borderless = false) {
    const auto paint = [&](int start, int columns, bool on_right) {
        for (int y = 0; y < frame.height(); ++y) {
            auto row = frame.row(y) + start;
            std::fill_n(row, columns, borderless ? 0xfff7f4e8u : 0xffe5e9edu);
            if (!borderless) row[on_right ? 0 : columns - 1] = 0xff697583u;
            const int screen_y = screen_top + y - label_top;
            if (y < label_top || y >= label_top + label_height || screen_y % 29 >= 18) continue;
            const int length = 16 + screen_y / 29 % 5;
            const int indent = screen_y % 29 < 9 ? 6 : 29;
            for (int x = 0; x < length; ++x)
                if ((x / 3 + screen_y) % 5) row[indent + x] = 0xff354052u;
        }
    };
    if (left) paint(0, 63, false);
    if (right) paint(frame.width() - 56, 56, true);
}
} // namespace scroll_fixture
