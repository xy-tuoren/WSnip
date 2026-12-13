#pragma once

#include "core/image.hpp"
#include "scroll_article_fixture.hpp"

#include <algorithm>

namespace scroll_fixture {
struct SplitRefresh {
    int previous, position, cut;
    bool old_below;

    template<class Page> wsnip::Image frame(const Page& page) const {
        auto image = page.frame(position);
        const auto old = page.frame(previous);
        const int first = old_below ? cut : 0, end = old_below ? image.height() : cut;
        for (int y = first; y < end; ++y) std::copy_n(old.row(y), image.width(), image.row(y));
        return image;
    }
};

struct WideningArticle {
    static constexpr int width = 320, height = 560, edge = 80, outer = 72, first = 715, last = 744;
    static constexpr int start = 0, end = 596;
    static constexpr std::array offsets{0, 104, 184, 264, 344, 424, end};
    static constexpr wsnip::Rect crop{0, 238, width, 322};
    static constexpr uint32_t paper = 0xfff7f4e8;
    bool right, widen{true};
    wsnip::Image text = article(width, 1300, 547);
    wsnip::Image menu = article(60, height, 3693);

    wsnip::Image frame(int offset) const {
        return render(offset, 0, height, height);
    }

    wsnip::Image expected(int begin, int finish) const {
        return render(begin, crop.top, finish - begin + crop.bottom, crop.bottom);
    }

private:
    wsnip::Image render(int offset, int top, int bottom, int menu_end) const {
        auto image = text.crop({0, offset + top, width, offset + bottom});
        for (int y = top; y < bottom; ++y) {
            auto* row = image.row(y - top);
            const int pos = offset + y;
            std::fill_n(row, edge, paper);
            if (y < menu_end && y % 24 < 12) std::copy_n(menu.row(y), menu.width(), row);
            row[edge] = 0xff000000u | (0x004141u * (pos + 1));
            if (widen && pos >= first && pos < last) for (int x = outer; x < edge; ++x)
                row[x] = 0xff111111u + (x + pos - first) * 0x00010101u;
        }
        if (right) image.flip_horizontal();
        return image;
    }
};

struct ArticleAbovePane : WideningArticle {
    int boundary;

    wsnip::Image frame(int offset) const {
        const WideningArticle& source = *this;
        return SplitRefresh{0, offset, boundary, true}.frame(source);
    }
};

// The second jump is longer than the selection. The same glyphs appear
// in both copies of the gap, rounded differently by the compositor.
struct RoundedArticle {
    static constexpr int width = WideningArticle::width, height = WideningArticle::height;
    static constexpr int start = 0, end = 280;
    static constexpr std::array offsets{start, 104, end};
    static constexpr auto crop = WideningArticle::crop;
    WideningArticle page;
    explicit RoundedArticle(bool right) : page{right, false} {}

    static void draw(wsnip::Image& image, int top, bool rounded) {
        for (int i = 0; i < 24; ++i) {
            const int y = 458 + i / 6 * 7 - top;
            if (y < 0 || y >= image.height()) continue;
            auto* row = image.row(y);
            const int x = 118 + 12 * (i % 6);
            row[x - 1] = 0xff303030u;
            row[x] = !rounded ? 0xff838383u : (i % 2 ? 0xff838384u : 0xff838382u);
            row[x + 1] = 0xfff7f4e8u;
        }
    }
    wsnip::Image frame(int offset) const {
        auto image = page.frame(offset);
        draw(image, offset, offset == end);
        return image;
    }
    wsnip::Image expected(int begin, int finish) const {
        auto image = page.expected(begin, finish);
        draw(image, begin + crop.top, false);
        return image;
    }
};

struct CardEdgeArticle {
    static constexpr int width = WideningArticle::width, height = WideningArticle::height;
    static constexpr int start = 0, end = 244;
    static constexpr std::array offsets{start, 104, end};
    static constexpr auto crop = WideningArticle::crop;
    WideningArticle page;
    bool paired;
    explicit CardEdgeArticle(bool right, bool mirror = false) : page{right, false}, paired(mirror) {}

    void draw(wsnip::Image& image, int top, bool final) const {
        // Two compositing passes give the corners different coverage.
        // Every changed pixel has two exactly matching adjacent shades.
        const int left = page.right ? 0 : page.edge, right = left + width - page.edge;
        if (paired) {
            for (int i = -3; i < 10; ++i) {
                const int y = end + crop.bottom - 45 + i - top;
                if (y < 0 || y >= image.height()) continue;
                for (int side : {0, 1}) {
                    const int x = side ? right - 16 - i : left + 16 + i;
                    std::fill_n(image.row(y) + x - 5, 11, 0xffe0e0e0u);
                    std::fill_n(image.row(y) + x + (side ? -5 : 1), 5, 0xff303030u);
                    if (i >= 0 && i < 7) image.row(y)[x] = final ? 0xff858585u : 0xff808080u + side;
                }
            }
            return;
        }
        for (int side : {0, 1}) for (int i = 0; i < 7; ++i) {
            const int y = end + crop.bottom - 18 + i - top;
            if (y < 0 || y >= image.height()) continue;
            const int x = side ? right - 16 - i : left + 16 + i;
            image.row(y)[x - 1] = 0xff303030u;
            image.row(y)[x] = !final ? 0xff808080u : side ? 0xff606060u : 0xffa0a0a0u;
            image.row(y)[x + 1] = 0xffe0e0e0u;
        }
    }
    wsnip::Image frame(int offset) const {
        auto image = page.frame(offset);
        draw(image, offset, offset == end);
        return image;
    }
    wsnip::Image expected(int begin, int finish) const {
        auto image = page.expected(begin, finish);
        draw(image, begin + crop.top, true);
        return image;
    }
};

struct ShadowFlingPage {
    static constexpr int width = 320, height = 560, menu = 72, bar = 38, jump = 328;
    static constexpr int start = 0, middle = 104, end = middle + jump;
    static constexpr wsnip::Rect crop{0, 232, width, 328};
    static constexpr std::array offsets{start, middle, end};
    static constexpr uint32_t paper = 0xfff7f4e8u;
    bool right;
    wsnip::Image directory = article(menu, height, 8283);
    wsnip::Image content{width, end + height, paper};

    explicit ShadowFlingPage(bool mirror) : right(mirror) {
        for (int y = 0; y < content.height(); ++y) {
            // In the overlap the right half of the article is empty.
            const int stop = y >= end && y < middle + height ? 190 : width;
            for (int x = menu; x < stop; ++x) {
                const unsigned pixel = (y * 31337u + x * 11351u + (x ^ y) * 5567u) * 26317u;
                content.row(y)[x] = 0xff303030u | (pixel & 0x00cfcfcfu);
            }
        }
    }
    wsnip::Image frame(int offset) const {
        auto image = content.crop({0, offset, width, offset + height});
        for (int y = 0; y < height; ++y) {
            auto* row = image.row(y);
            if (y < bar) {
                const auto tint = offset == middle ? 0x00010101u : 0u;
                std::fill_n(row, width, (y < bar - 2 ? 0xff3a4145u : 0xfffefefeu) + tint);
            } else {
                if (y % 24 < 12) std::copy_n(directory.row(y), menu, row);
                if (y < bar + 24) for (int x = menu; x < width; ++x)
                    row[x] -= (1 + (bar + 23 - y) / 3) * 0x00010101u;
            }
        }
        if (right) image.flip_horizontal();
        return image;
    }
    wsnip::Image expected(int begin, int finish) const {
        auto image = content.crop({0, begin + crop.top, width, finish + crop.bottom});
        for (int y = crop.top; y < crop.bottom; ++y)
            if (y % 24 < 12) std::copy_n(directory.row(y), menu, image.row(y - crop.top));
        if (right) image.flip_horizontal();
        return image;
    }
};

struct AlternatingHatch {
    static constexpr int width = 320, height = 560, start = 0, end = 218;
    static constexpr std::array offsets{start, 110, end};
    static constexpr wsnip::Rect crop{0, 238, width, 322};
    int slope;
    wsnip::Image page = article(width, height + end, 7451);

    static void draw(wsnip::Image& image, int screen_top, int direction, int columns, int period) {
        for (int y = 0; y < image.height(); ++y) for (int x = 0; x < columns; ++x) {
            const int row = screen_top + y;
            const bool stroke = ((x + direction * row) % period + period) % period < 3;
            const auto color = stroke ? (row & 1 ? 0xff8090a0u : 0xff8294a5u) : 0xffd2dae1u;
            image.row(y)[x] = image.row(y)[image.width() - 1 - x] = color;
        }
    }

    wsnip::Image frame(int offset) const {
        auto image = page.crop({0, offset, width, offset + height});
        draw(image, 0, slope, 36, 8);
        return image;
    }

    wsnip::Image expected(int first, int last) const {
        auto image = page.crop({0, first + crop.top, width, last + crop.bottom});
        draw(image, first + crop.top, slope, 36, 8);
        return image;
    }
};

// The diagonal hatch is fixed to the window. Vertical borders change shade
// where an article panel starts, even when the tile underneath is identical.
struct PatternedWindow {
    static constexpr int width = 320, height = 560, columns = 36, period = 7;
    static constexpr int origin = 600, start = 0, settled = 166, end = 313;
    static constexpr std::array offsets{start, 82, settled, 250, end};
    wsnip::Image text = article(width, 1800, 9487);
    int header{0};
    bool reverse{};
    bool undo_before_last{};

    wsnip::Image frame(int position) const { return render(position, height, 0); }
    wsnip::Image expected(int first, int last) const { return render(first, height + last - first, first); }

private:
    wsnip::Image render(int position, int length, int phase) const {
        auto image = text.crop({0, origin + position, width, origin + position + length});
        for (int y = 0; y < length; ++y) {
            auto* row = image.row(y);
            if (y < header) {
                std::copy_n(text.row(y + 33), width, row);
                if (y >= header - 2) std::fill_n(row, width, 0xff221c1cu);
                continue;
            }
            const bool shaded = (origin + position + y) % 127 < 52;
            row[columns] = row[width - 1 - columns] = shaded ? 0xff222a29u : 0xff131b1au;
            for (int x = 0; x < columns; ++x) {
                const int delta = reverse ? -(phase + y) : phase + y;
                const bool stroke = ((x + delta) % period + period) % period < 2;
                auto color = 0xff131b1au + (stroke ? 0x00171614u : 0u);
                if (x < 2) color += 0x00040404u;
                if (x >= columns - 2) color += shaded ? 0x00111111u : 0x00070707u;
                row[x] = row[width - 1 - x] = color;
            }
        }
        return image;
    }
};

// The two sides scroll together. Only one slide and its caption change.
struct PatternedSlideshow {
    static constexpr int width = PatternedWindow::width, height = PatternedWindow::height, start = 0;
    int sign;
    bool right;
    bool has_caption{true};
    int middle{sign * 82}, end{sign * 174};
    std::array<int, 3> offsets{start, middle, end};
    PatternedWindow page{};

    wsnip::Image frame(int position, bool cover = false) const {
        return render(page.frame(position), position, position == end, cover);
    }
    wsnip::Image expected(int first, int last) const {
        return render(page.expected(first, last), first, first == end || last == end, false);
    }
private:
    wsnip::Image render(wsnip::Image image, int position, bool changed, bool cover) const {
        const int cut = middle + (sign > 0 ? height : 0);
        const int left = right ? width - 148 : 48;
        for (int y = 0; y < image.height(); ++y) {
            const int distance = sign > 0 ? cut - position - y : position + y - cut + 1;
            const bool caption = has_caption && distance > 192 && distance <= 212;
            if (!caption && (distance > 176 || distance < -48)) continue;
            for (int x = 0; x < 100; ++x) {
                if (caption && (x < 30 || x >= 70)) continue;
                const bool stroke = ((x + distance * distance) % 11) < 4;
                image.row(y)[left + x] = changed ? (stroke && !cover ? 0xffcc9260u : 0xfffff0d9u)
                                                 : (stroke ? 0xff397789u : 0xff121922u);
            }
        }
        return image;
    }
};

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
