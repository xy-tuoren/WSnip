#pragma once

#include "core/image.hpp"

#include <array>

namespace scroll_fixture {

// The right menu contains a picture taller than half the selection.
// The background behind both fixed menus gradually changes at the footer.
struct CenteredMenus {
    using Image = wsnip::Image;
    static constexpr int width = 360, height = 456, side = 100, footer = 602;
    static constexpr wsnip::Rect crop{0, 184, width, 272};
    static constexpr int start = 0, end = 493;
    static constexpr std::array offsets{start, 126, 165, 263, 336, 407, end};
    static constexpr bool undo_before_last = true;
    static constexpr int settled = offsets[offsets.size() - 3];
    static constexpr uint32_t paper = 0xff1f1f22u;
    bool mirrored{};
    int period{8};

    uint32_t background(int x, int y) const {
        if (y < footer) return paper;
        const unsigned level = 1 + (y - footer) / 7 + (x % period);
        return paper + level * 0x010101u;
    }

    static uint32_t ink(int x, int y) {
        return 0xff000000u | ((x * 0x19765u + y * 0x58627u + (x ^ y) * 2131u) & 0xffffffu);
    }

    Image render(int first, int count, int screen_top, int menu_height) const {
        Image image(width, count);
        for (int i = 0; i < count; ++i) {
            const int y = first + i, sy = screen_top + i;
            auto* row = image.row(i);
            for (int x = 0; x < width; ++x) {
                if (x >= side && x < width - side) {
                    row[x] = ink(x, y);
                    continue;
                }
                row[x] = background(x, y);
                if (i >= menu_height) continue;
                const int column = mirrored ? width - 1 - x : x;
                if (column >= 16 && column < side - 18 && sy > 72 && sy < 365 &&
                    sy % 37 < 10 && (column % 7 < 4)) row[x] = 0xffcfd7e8u;
                if (column >= width - side + 12 && column < width - 12 &&
                    sy >= crop.top + 6 && sy < crop.bottom - 6) row[x] = ink(column, sy + 719);
            }
        }
        return image;
    }

    Image frame(int offset) const { return render(offset, height, 0, height); }
    Image expected(int first, int last) const {
        return render(first + crop.top, crop.height() + last - first, crop.top, crop.height());
    }
};
} // namespace scroll_fixture
