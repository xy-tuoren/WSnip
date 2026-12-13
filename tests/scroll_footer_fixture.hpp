#pragma once

#include "scroll_reflow_fixture.hpp"

#include <array>

namespace scroll_fixture {
struct LateFooterPage {
    using Image = wsnip::Image;
    static constexpr int w = 320, h = 560, side = 56, edge = 480, before = 192, first = 332, stopped = 228;
    static constexpr uint32_t paper = 0xfff7f4e8;
    bool shadow{}, menus{};
    Image page = scroll_fixture::wrapped_text(w, 1700, 557);
    Image banner = scroll_fixture::wrapped_text(w, h - edge, 1387);
    Image labels = scroll_fixture::wrapped_text(side, h + before, 793);
    static uint32_t shade(uint32_t pixel, int amount) {
        uint32_t color = 0xff000000;
        for (int shift : {0, 8, 16})
            color |= ((((pixel >> shift) & 255) * (255 - amount) + 127) / 255) << shift;
        return color;
    }
    Image frame(int pos, bool show) const {
        Image view = page.crop({0, pos, w, pos + h});
        if (menus) for (int y = 0; y < h; ++y) {
            const int row = std::min(pos, stopped) + y;
            for (int x : {0, w - side}) {
                auto* dest = view.row(y) + x;
                std::fill_n(dest, side, paper);
                if (row < before + h - 24) std::copy_n(labels.row(row), side, dest);
            }
        }
        if (show) for (int y = edge; y < h; ++y) {
            auto* row = view.row(y);
            const int i = y - edge, size = shadow ? 4 : 0;
            if (i < size) {
                for (int x = 0; x < w; ++x) row[x] = shade(row[x], 4 * (i + 1));
            } else if (i < size + 2) std::fill_n(row, w, 0xff989898);
            else std::copy_n(banner.row(i), w, row);
        }
        return view;
    }
    Image expected(int pos, bool show) const {
        auto result = page.crop({0, 0, w, pos + h});
        if (menus) for (int y = 0; y < result.height(); ++y) for (int x : {0, w - side}) {
            auto* row = result.row(y) + x;
            std::fill_n(row, side, paper);
            if (y < before + h - 24) std::copy_n(labels.row(y), side, row);
        }
        if (show) {
            const auto tail = frame(pos, true);
            std::copy_n(tail.row(edge), w * (h - edge), result.row(pos + edge));
        }
        return result;
    }
};

// The user selected only 48 moving rows above a much taller notice.
// A directory stays on screen until it reaches the end of its range.
struct BannerPage {
    using Image = wsnip::Image;
    static constexpr int width = 384, height = 560, edge = 408, side = 96;
    static constexpr int start = 0, end = 449, release = 328;
    static constexpr wsnip::Rect crop{0, edge - 48, width, height - 16};
    static constexpr std::array offsets{start, 72, 155, 232, 310, 391, end};
    static constexpr uint32_t paper = 0xfff7f4e8u;
    bool mirror{}, menu{}, unpin{};
    Image article = wrapped_text(width, height + end, 2407);
    Image links = wrapped_text(side, height + end, 7181);
    Image banner = wrapped_text(width, height - edge, 519);
    BannerPage(bool left, bool sidebar, bool stop = false) : mirror(left), menu(sidebar), unpin(stop) {
        for (int y = 0; y < 5; ++y) std::fill_n(banner.row(y), width, 0xff19435au);
        for (int y = 185; y < edge; ++y) {
            if ((y % 41) < 7) std::fill_n(links.row(y), side, paper);
            if (y == 248 || y == 250) std::fill_n(links.row(y), side, 0xff8293a7u);
        }
        // Sampling the most common color of each column here can
        // turn these strokes into long stripes in the exported margin.
        for (int y = crop.top; y < edge; ++y) for (int x = 5; x < side - 5; ++x)
            if (y % 43 < 34 && x % 7 < 3) links.row(y)[x] = 0xff1d263eu;
    }

    Image frame(int pos) const {
        auto view = article.crop({0, pos, width, pos + height});
        if (menu) for (int y = 0; y < edge; ++y)
            std::copy_n(links.row(y + (unpin ? std::max(0, pos - release) : 0)), side, view.row(y) + width - side);
        std::copy_n(banner.row(0), width * (height - edge), view.row(edge));
        if (mirror) view.flip_horizontal();
        return view;
    }

    Image expected(int first, int last) const {
        auto image = article.crop({0, first + crop.top, width, last + crop.bottom});
        if (menu) for (int y = 0; y < last - first + edge - crop.top; ++y) {
            auto* row = image.row(y) + width - side;
            if (y < edge - crop.top) std::copy_n(links.row(y + crop.top), side, row);
            else if (unpin && y >= release + edge - crop.top) std::copy_n(links.row(y + crop.top - release), side, row);
            else std::fill_n(row, side, paper);
        }
        std::copy_n(banner.row(0), width * (crop.bottom - edge), image.row(last - first + edge - crop.top));
        if (mirror) image.flip_horizontal();
        return image;
    }
};
} // namespace scroll_fixture
