#pragma once

#include "scroll_article_fixture.hpp"

#include <algorithm>
#include <array>

namespace scroll_fixture {
// A menu sticks after 24 pixels, scrolls its links independently, then
// travels with the article again once the page reaches its last section.
struct ShadowPage {
    static constexpr int width = 480, height = 640, menu = 136, text = width - menu;
    static constexpr int header = 64, footer = 568, start = 0, sticky = 24, release = 280, end = 400;
    static constexpr int before = start;
    static constexpr wsnip::Rect crop{0, 56, width, 176};
    static constexpr uint32_t paper = 0xfff7f4e8, ink = 0xff243651;
    static constexpr std::array offsets{start, 112, 160, 240, 320, end};
    static constexpr std::array undo_positions{320, 240};
    bool left, animate{};
    wsnip::Image page = make_article();
    wsnip::Image directory = make_directory();

    static wsnip::Image make_article() {
        auto pixels = article(width, height + end, 799);
        for (int y = 0; y < pixels.height(); ++y) {
            auto* row = pixels.row(y);
            for (int x = 0; x < text; ++x)
                if (row[x] != paper) row[x] += y % 11;
        }
        return pixels;
    }

    static wsnip::Image make_directory() {
        wsnip::Image labels(menu, height + end, paper);
        for (int y = 0; y < labels.height(); ++y) {
            if ((y + 8) % 24 >= 12) continue;
            labels.row(y)[0] = ink;
            for (int x = 9; x < menu - 12; ++x) {
                const auto bits = (y * 1337u + x * 59u) * 2654435761u;
                if (bits & 0x01000000u) labels.row(y)[x] = ink + (bits & 31u);
            }
        }
        return labels;
    }

    bool expects_pause(int position) const { return position == 112; }

    wsnip::Image frame(int offset) const {
        auto frame = page.crop({0, offset, width, offset + height});
        const int shift = std::min(sticky, offset) + std::max(0, offset - release);
        for (int y = 0; y < height; ++y) {
            auto* row = frame.row(y);
            row[text - 1] = 0xff000000u | ((offset + y + 1) * 0x1011u);
            std::copy_n(directory.row(y + shift), menu, row + text);
            if (offset >= sticky && y + shift >= 153 && y + shift < 174)
                std::fill_n(row + text, 21, 0xffaabbcc);
            if (animate && offset >= 208 && y + shift >= 292 && y + shift < 374)
                std::copy_n(directory.row(y + shift + 96), menu, row + text);
            if (offset >= sticky && y < header) {
                std::fill_n(row, text, 0xffd0d0d0u + (offset % 13) * 0x010101u);
                std::fill_n(row + text, menu, paper);
                if (y > 10 && y < 36) for (int x = 8; x < 180; x += 6) row[x] = ink;
            }
            if (offset >= sticky && y >= header && y < header + 16) {
                const int opacity = header + 16 - y;
                for (int x = 0; x < width; ++x) {
                    const auto p = row[x];
                    row[x] = 0xff000000u;
                    for (int bit : {0, 8, 16})
                        row[x] |= ((((p >> bit) & 255u) * (255 - opacity) + 127) / 255) << bit;
                }
            }
            if (y >= footer) std::fill_n(row, width, 0xff283850u);
        }
        if (left) frame.flip_horizontal();
        return frame;
    }

    wsnip::Image expected(int first, int last) const {
        auto image = page.crop({0, first + crop.top, width, last + crop.bottom});
        const auto head = frame(first);
        for (int y = 0; y < image.height(); ++y) {
            auto* row = image.row(y);
            const int pos = first + crop.top + y;
            row[text - 1] = 0xff000000u | ((pos + 1) * 0x1011u);
            if (pos < crop.bottom + sticky) std::copy_n(directory.row(pos), menu, row + text);
            else if (pos >= crop.bottom + release) {
                // When the menu unpins, only the newly exposed lines
                // appear, with the link list at its latest position.
                const int label = pos - release + sticky;
                const bool advanced = animate && label >= 292 && label < 374;
                std::copy_n(directory.row(label + (advanced ? 96 : 0)), menu, row + text);
            } else std::fill_n(row + text, menu, paper);
        }
        if (left) image.flip_horizontal();
        std::copy_n(head.row(crop.top), width * crop.height(), image.row(0));
        return image;
    }
};

// A short selection in the middle of a taller window. A fast wheel
// step crosses the entire selection. The shaded header and the footer
// both fall inside the two frames' overlap, outside the selection.
struct CenteredArticle {
    static constexpr int width = ShadowPage::width, height = ShadowPage::height;
    static constexpr int start = 248, end = start;
    static constexpr wsnip::Rect crop{0, 256, width, 376};
    static constexpr std::array offsets{start, 0, end};
    ShadowPage source;

    wsnip::Image frame(int position) const { return source.frame(source.sticky + position); }

    wsnip::Image expected(int first, int last) const {
        const int top = first + crop.top + source.sticky;
        auto image = source.page.crop({0, top, width, last + crop.bottom + source.sticky});
        for (int y = 0; y < image.height(); ++y) {
            auto* row = image.row(y);
            row[source.text - 1] = 0xff000000u | ((top + y + 1) * 0x1011u);
            if (y < crop.height())
                std::copy_n(source.directory.row(crop.top + source.sticky + y), source.menu, row + source.text);
            else std::fill_n(row + source.text, source.menu, source.paper);
        }
        if (source.left) image.flip_horizontal();
        return image;
    }
};
} // namespace scroll_fixture
