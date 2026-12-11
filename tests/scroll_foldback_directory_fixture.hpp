#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
// Narrow overlaps with fixed header and footer, plus a viewport-relative section marker.
struct FoldbackDirectoryPage {
    static constexpr int width = 320, height = 240, top = 30, bottom = 24, panel_width = 92;
    static constexpr int start = 810, end = 1200;
    static constexpr std::array offsets{start, 657, 521, 364, 222, 69, 0, 0, 151, 309, 440, 593, 744, 902, 1033, 1186, end};

    wsnip::Image page{width, end + height, 0xffffffff};
    wsnip::Image menu{panel_width, height - top - bottom, 0xffededed};
    bool mirrored;

    explicit FoldbackDirectoryPage(bool mirror = false) : mirrored(mirror) {
        for (int i = 0, y = 5; y < page.height(); ++i, y += 18)
            text(page, 108, y, 5 + i * 7 % 16, i / 4, 0xff333333);
        for (int y = 0; y < page.height(); ++y) {
            const auto shade = static_cast<uint8_t>(((y ^ (y >> 5)) * 179) >> 2);
            fill(page, {97, y, 104, y + 1}, 0xff000000u | shade * 0x010101u);
        }
        // This marker looks like the highlight in the directory but moves with the document.
        fill(page, {104, 124, 107, 136}, blue);
        fill(menu, {panel_width - 2, 0, panel_width, menu.height()}, 0xffb8b8b8);
        for (int i = 0, y = 12; y < menu.height() - 14; ++i, y += 18)
            text(menu, 8, y, 7 + i % 2, 700 + i, 0xff404040);
    }

    wsnip::Image frame(int offset) const { return expected(offset, offset); }

    wsnip::Image expected(int first, int last) const {
        auto image = page.crop({0, first, width, last + height});
        const int highlight = 20 + (first / 150 % 8) * 18;
        for (int y = top; y < image.height() - bottom; ++y) {
            const int line = y - top;
            std::copy_n(menu.row(line < menu.height() ? line : 0), panel_width, image.row(y));
            if (line < menu.height() && line >= highlight && line < highlight + 12)
                std::fill_n(image.row(y) + 5, 3, blue);
        }
        fill(image, {0, 0, width, top}, 0xffeff2f5);
        fill(image, {0, image.height() - bottom, width, image.height()}, 0xff2a2c31);
        for (int x = 14; x < 104; x += 9) {
            fill(image, {x, 10, x + 3, 20}, 0xff333333);
            fill(image, {x, image.height() - bottom + 7, x + 3, image.height() - bottom + 17}, 0xffc9c9c9);
        }
        fill(image, {0, top - 2, width, top}, 0xffb5b5b5);
        if (mirrored) image.flip_horizontal();
        return image;
    }

private:
    static constexpr uint32_t blue = 0xff1e6ee6;

    static void fill(wsnip::Image& image, wsnip::Rect area, uint32_t color) {
        area = intersect(area, image.bounds());
        for (int y = area.top; y < area.bottom; ++y)
            std::fill_n(image.row(y) + area.left, area.width(), color);
    }

    static void text(wsnip::Image& image, int x, int y, int chars, unsigned seed, uint32_t ink) {
        auto random = seed * 2654435761u + 12345u;
        for (int i = 0; i < chars; ++i) {
            random = random * 1103515245u + 12345u;
            const int glyph = x + i * 9;
            const int stem = glyph + static_cast<int>((random >> 28) % 6);
            const int cross = y + static_cast<int>((random >> 20) & 7);
            fill(image, {stem, y, stem + 2, y + 10}, ink);
            fill(image, {glyph, cross, glyph + 7, cross + 2}, ink);
        }
    }
};
} // namespace scroll_fixture
