#pragma once

#include "scroll_reflow_fixture.hpp"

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
} // namespace scroll_fixture
