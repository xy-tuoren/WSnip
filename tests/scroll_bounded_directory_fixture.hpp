#pragma once

#include "scroll_article_fixture.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>

namespace scroll_fixture {
// The outside controls are fixed from the beginning. After the introduction
// scrolls away an adjacent column of links sticks beside them.
struct ExpandingDirectoryPage {
    static constexpr int width = 360, height = 264, start = 0, sticky = 146, end = 602;
    static constexpr int outer = 301, inner = 238;
    static constexpr uint32_t paper = 0xfff7f4e8u;
    static constexpr std::array offsets{start, 69, sticky, 210, 266, 341, 380, 453, 510, end};
    bool mirrored{};
    bool repeated{};
    wsnip::Image text = article(width, height + end, 843);

    wsnip::Image frame(int offset) const {
        auto result = text.crop({0, offset, width, offset + height});
        for (int y = 0; y < height; ++y) {
            std::copy_n(text.row(y) + outer, width - outer, result.row(y) + outer);
            if (offset > sticky && !repeated)
                std::copy_n(text.row(y + sticky) + inner, outer - inner, result.row(y) + inner);
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }

    wsnip::Image expected(int first, int last) const {
        auto result = text.crop({0, first, width, last + height});
        for (int y = height; y < result.height(); ++y) {
            const int x = y >= height + sticky && !repeated ? inner : outer;
            std::fill(result.row(y) + x, result.row(y) + width, paper);
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};

// The toolbar hides on the first gesture, then returns before the menu
// stops moving. Its logo must not replace the rows under the second copy.
struct ToolbarMenuPage {
    static constexpr int width = 360, height = 264, start = 0, first = 66, stop = 140, bar = 24, end = 401;
    static constexpr uint32_t paper = 0xfff7f4e8u;
    static constexpr std::array offsets{start, first, stop, 195, 266, 317, end};
    bool mirrored;
    bool hides;
    wsnip::Image text = article(width, height + end, 1163);

    wsnip::Image frame(int pos) const { return draw(pos, height); }
    wsnip::Image expected(int, int last) const { return draw(0, height + last); }

private:
    wsnip::Image draw(int pos, int size) const {
        auto result = text.crop({0, pos, width, pos + size});
        const int menu = std::min(pos, stop);
        for (int y = 0; y < size; ++y) {
            auto* row = result.row(y);
            if (y + menu >= height + stop) std::fill_n(row, 60, paper);
            else std::copy_n(text.row(y + menu), 60, row);
            std::fill_n(row + 60, 20, paper);
            if (y >= bar || (hides && pos == first)) continue;
            std::fill_n(row, width, paper);
            if (y >= 2 && y < 13) {
                std::fill_n(row + 14 + y % 3, 24, 0xffda202fu);
                std::fill_n(row + 141, 55 + y % 3, 0xff253045u);
            }
            if (y + 1 == bar) std::fill_n(row, width, 0xff131313u);
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};

// Part of a round button lies over the scrolling article. The rest is on
// the directory whose first screen is already being kept.
struct EdgeButtonPage {
    static constexpr int width = 400, height = 396, start = 0, end = 455;
    static constexpr int edge = 318, center = 255, radius = 28, x = edge + 14;
    static constexpr uint32_t paper = 0xfff7f4e8u;
    static constexpr std::array offsets{0, 73, 134, 204, 280, 348, 400, end};
    bool mirrored;
    wsnip::Image text = article(width, height + end, 843);

    wsnip::Image frame(int pos) const { return draw(pos, height); }
    wsnip::Image expected(int, int last) const { return draw(0, height + last); }

private:
    wsnip::Image draw(int pos, int size) const {
        auto result = text.crop({0, pos, width, pos + size});
        for (int y = 0; y < size; ++y) {
            auto* row = result.row(y);
            std::fill(row + edge, row + width, paper);
            if (y < 158) std::copy_n(text.row(y) + edge + 5, width - edge - 5, row + edge + 5);
            for (int dx = -radius; dx <= radius; ++dx) {
                const int dy = y - center;
                if (dx * dx + dy * dy < radius * radius)
                    row[x + dx] = std::abs(dx) < 2 && std::abs(dy) < 12 ? 0xfff7f7f7u : 0xff4889c4u;
            }
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};

// The links settle ten pixels lower on screen while the article advances.
// If even one link changes color the new strip must remain available.
struct DriftingMenuPage {
    static constexpr int width = 360, height = 264, start = 0, end = 602, edge = 301;
    static constexpr int stop = 146, settled = 210, pending = 266, drift = 10, links = 238;
    static constexpr uint32_t paper = 0xfff7f4e8u;
    static constexpr std::array offsets{start, 69, stop, settled, pending, 341, 380, 453, 510, end};
    bool mirrored;
    bool changed;
    wsnip::Image text = article(width, height + end, 843);

    wsnip::Image frame(int pos) const { return draw(pos, height); }
    wsnip::Image expected(int, int last) const { return draw(0, height + last); }
private:
    wsnip::Image draw(int pos, int size) const {
        auto result = text.crop({0, pos, width, pos + size});
        const bool live = size == height;
        const int menu = pos > stop ? stop - drift : pos;
        for (int y = 0; y < size; ++y) {
            auto* row = result.row(y);
            const bool waiting = !live && size == height + pending;
            // Until the second, different step, both unconfirmed strips
            // remain visible. A changed link keeps the first of them.
            const bool keep_change = !live && y >= height + stop &&
                (waiting || (changed && y < height + settled));
            const int source = y < height + settled ? settled : pending;
            const int line = keep_change ? y - (source - stop + drift) : menu + y;
            std::fill(row + links, row + width, paper);
            if (y < height) std::copy_n(text.row(y) + edge, width - edge, row + edge);
            std::copy_n(text.row(line) + links, edge - links, row + links);
            if (line >= 310) {
                std::fill(row + links, row + edge, paper);
                if ((line >= 355 && line < 365) || (line >= 375 && line < 386)) {
                    for (int x = links + 6; x < edge - 6; ++x)
                        if ((x + line / 3) % 11 < 6) row[x] = 0xff424446u + static_cast<uint32_t>(line);
                }
            }
            if (changed && (pos > stop || keep_change) && line == 377) row[266] = 0xffca2125;
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};

// A horizontal gradient scrolls behind an otherwise stationary toolbar.
// The left and right blank gaps expose its original raster on every row.
struct ShadedDirectoryPage {
    static constexpr int width = 360, height = 264, start = 0, end = 602;
    static constexpr int left = 64, right = 238, settled = 453;
    static constexpr std::array offsets{start, 69, 146, 210, 266, 341, 380, 453, 510, end};
    bool mirrored;
    int period;
    bool undo_before_last{};
    ExpandingDirectoryPage base{};

    wsnip::Image frame(int offset) const { return render(base.frame(offset), offset, true); }
    wsnip::Image expected(int first, int last) const { return render(base.expected(first, last), first, false); }
    uint32_t backdrop(int x, int y) const {
        if (y < 542 || y >= 747) return base.paper;
        const auto shade = 1 + (y - 542) / 14 + ((x % period) * 3 + y) % period;
        return base.paper - static_cast<uint32_t>(shade) * 0x010101u;
    }
private:
    wsnip::Image render(wsnip::Image image, int offset, bool live) const {
        for (int y = 0; y < image.height(); ++y) {
            auto* row = image.row(y);
            if (live || y < height) std::copy_n(base.text.row(y), left, row);
            else std::fill_n(row, left, base.paper);
            for (int x = 0; x < width; ++x) {
                if (x < 16 || x >= width - 16 || (x >= left - 12 && x < left + 12) ||
                    (x >= right - 8 && x < right + 8)) row[x] = base.paper;
                const auto paper = backdrop(x, offset + y);
                if (row[x] == base.paper) row[x] = paper;
                else if (x < left && x >= 20 && x < 44) {
                    const auto delta = (base.paper & 255u) - (paper & 255u);
                    row[x] -= (delta / 2) * 0x010101u;
                }
            }
        }
        if (mirrored) image.flip_horizontal();
        return image;
    }
};

// The main article and both directories share a background. One directory moves
// with its container at both ends, while the other stays fixed at every offset.
struct BoundedDirectoryPage {
    static constexpr int width = 320, height = 220, length = 1290, start = 470, end = length - height;
    static constexpr int header = 113, footer = 1157, left = 69, right = 244, card_top = 166;
    static constexpr std::array offsets{start, 419, 363, 308, 264, 218, 170, 121, 69, 21, 0,
                                        58, 119, 183, 249, 315, 378, 438, 500, 556,
                                        601, 655, 712, 768, 821, 880, 936, 989, 1040, end};

    wsnip::Image page = article(width, length, 653);
    wsnip::Image menu = article(width, height, 3389);
    bool card, mirrored;

    BoundedDirectoryPage(bool show_card, bool mirror) : card(show_card), mirrored(mirror) {
        constexpr uint32_t paper = 0xfff7f4e8u;
        for (int y = 0; y < length; ++y) {
            if (y >= header && y < footer) std::fill_n(page.row(y), left, paper);
            std::fill_n(page.row(y) + right, width - right, paper);
        }
        for (int y = footer; y < footer + 2; ++y) std::fill_n(page.row(y) + 3, 222, 0xff333333u);
        if (card) {
            for (int y = card_top; y < height; ++y) std::fill_n(menu.row(y) + right, width - right, 0xffd6dadeu);
            for (int y = card_top + 6; y < card_top + 9; ++y) std::fill_n(menu.row(y) + right + 6, 52, 0xff282a2cu);
        }
    }

    wsnip::Image frame(int offset) const {
        auto image = page.crop({0, offset, width, offset + height});
        const int panel_top = std::clamp(offset, header, footer - height);
        for (int y = 0; y < height; ++y) {
            const int menu_y = offset + y - panel_top;
            if (menu_y >= 0 && menu_y < height) std::copy_n(menu.row(menu_y), left, image.row(y));
            std::copy_n(menu.row(y) + right, width - right, image.row(y) + right);
        }
        if (mirrored) image.flip_horizontal();
        return image;
    }

    // These checkpoints are all after the camera has passed the upper container boundary.
    wsnip::Image expected(int first, int last) const {
        auto result = page.crop({0, first, width, last + height});
        for (int y = 0; y < height; ++y) {
            std::copy_n(menu.row(y), left, result.row(header - first + y));
            std::copy_n(menu.row(y) + right, width - right, result.row(start - first + y) + right);
        }
        if (card && last > start) {
            for (int y = card_top; y < height; ++y)
                std::copy_n(menu.row(y) + right, width - right, result.row(last - first + y) + right);
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};
} // namespace scroll_fixture
