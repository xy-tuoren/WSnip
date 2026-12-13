#pragma once

#include "core/image.hpp"

#include <algorithm>
#include <array>

namespace scroll_fixture {

// The sidebar scrolls with the body for only 34 more pixels. Its last
// link is hidden by the footer until the toolbar covers the top.
struct StoppingSidebar {
    using Image = wsnip::Image;
    static constexpr int width = 320, height = 560, footer = 58, bar = 68, rail = 216;
    static constexpr int start = 0, before = 58, stop = 92, crossing = 169, settled = 237, end = 398;
    static constexpr std::array offsets{start, before, crossing, settled, 320, settled, 320, end};
    static constexpr bool undo_before_last = true;
    static constexpr uint32_t paper = 0xfff9f9f9u;
    bool glass, mirrored;
    Image document{width, height + end, paper};
    Image banner{width, footer};

    StoppingSidebar(bool translucent, bool left) : glass(translucent), mirrored(left) {
        const auto ink = [](int x, int y) { return 0xff000000u | ((0x1ac9c7u * y + 0x6c4fu * x) & 0xffffffu); };
        for (int y = 0; y < document.height(); ++y) {
            auto* row = document.row(y);
            for (int x = 0; x < width; ++x) {
                if (x >= 194 && x < rail) continue;
                if (x >= rail && (y >= height - footer + stop - 6 || y % 21 >= 10 || x > width - 17)) continue;
                row[x] = ink(x, y);
            }
        }
        for (int y = 0; y < footer; ++y) {
            auto* row = banner.row(y);
            for (int x = 0; x < width; ++x) row[x] = x < 194 ? ink(x, y + 1164) : paper;
        }
    }

    bool expects_pause(int offset) const { return glass && offset == crossing; }

    Image plain(int first, int last) const {
        auto result = document.crop({0, first, width, last + height});
        std::copy(banner.pixels().begin(), banner.pixels().end(), result.row(result.height() - footer));
        return result;
    }

    Image expected(int first, int last) const {
        auto result = plain(first, last);
        if (mirrored) result.flip_horizontal();
        return result;
    }

    Image frame(int offset) const {
        if (offset <= stop) return expected(offset, offset);
        auto result = plain(offset, offset);
        for (int y = 0; y < height - footer; ++y) {
            auto* row = result.row(y);
            if (y >= bar) {
                std::copy_n(document.row(y + stop) + rail, width - rail, row + rail);
            } else if (glass) {
                for (int x = 0; x < width; ++x) row[x] = 0xff7f7f7fu + ((row[x] & 0x00fefefeu) >> 1);
                if (y >= 18 && y < 53) for (int x = 22; x < width - 22; ++x)
                    if (x % 17 < 10) row[x] = x % 17 < 5 ? 0xff101820u : paper;
            } else {
                std::fill_n(row, width, y + 2 >= bar ? 0xff979797u : 0xffc3d9e7u);
                if (y >= 18 && y < 53) std::fill_n(row + 66, 118, 0xff02993au + y * 143u);
            }
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};
} // namespace scroll_fixture
