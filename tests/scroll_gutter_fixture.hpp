#pragma once

#include "core/image.hpp"
#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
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
    explicit CardEdgeArticle(bool right) : page{right, false} {}

    void draw(wsnip::Image& image, int top, bool final) const {
        // Two compositing passes give the corners different coverage.
        // Every changed pixel has two exactly matching adjacent shades.
        const int left = page.right ? 0 : page.edge, right = left + width - page.edge;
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
