#pragma once

#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
// The two selected strips share a short repeated row group. Independently
// changing bars obstruct the opposite end of the expanded capture.
struct EdgeFlingPage {
    static constexpr int width = 320, height = 560, jump = 200;
    const wsnip::Rect selection;

    explicit EdgeFlingPage(bool near_bottom)
        : selection{0, near_bottom ? 440 : 40, width, near_bottom ? 520 : 120},
          bar_top_(near_bottom ? 0 : height - bar_height) {
        for (int y = 0; y < page_.height(); ++y)
            for (int x = 0; x < width; ++x) page_.row(y)[x] = gray((x / 3 + y * 19) ^ (y * y >> 4));
        constexpr int repeat_rows = 16;
        for (int y = 0; y < repeat_rows; ++y) {
            std::copy_n(page_.row(selection.bottom - repeat_rows + y), width, page_.row(selection.top + jump + y));
        }
    }

    wsnip::Image frame(int offset) const {
        auto image = page_.crop({0, offset, width, offset + height});
        for (int y = 0; y < bar_height; ++y)
            for (int x = 0; x < width; ++x)
                image.row(bar_top_ + y)[x] = gray(offset == 0 ? x / 5 + y * 7 : (x * 3) ^ (y * 11));
        return image;
    }

    wsnip::Image expected() const {
        return page_.crop({0, selection.top, width, selection.bottom + jump});
    }

private:
    static constexpr int bar_height = 60;
    static uint32_t gray(int value) { return 0xff000000u | (value & 255u) * 0x010101u; }
    wsnip::Image page_{width, 1200};
    int bar_top_;
};

struct FixedBarRepeatPage {
    static constexpr int width = 320, height = 480, bar = 50, first_step = 72, body = 100, alias = 56;
    const bool down;
    const wsnip::Rect selection;

    FixedBarRepeatPage(bool down, int jump)
        : down(down), selection(down ? wsnip::Rect{0, 10, width, bar + body}
                                     : wsnip::Rect{0, height - bar - body, width, height - 10}) {
        // Copy enough rows for the selected strip to match the wrong displacement.
        for (int y = 0; y < body - alias; ++y)
            std::copy_n(page_.row(first_step + alias + y), width, page_.row(first_step + jump + y));
        if (!down) {
            for (int y = 0; y < page_.height() / 2; ++y)
                std::swap_ranges(page_.row(y), page_.row(y) + width, page_.row(page_.height() - 1 - y));
        }
    }

    int end() const { return page_.height() - (height - 2 * bar); }
    int offset(int distance) const { return down ? distance : end() - distance; }
    wsnip::Image frame(int offset) const { return compose(offset, height); }

    wsnip::Image expected(int distance) const {
        return compose(offset(down ? 0 : distance), height + distance)
            .crop({0, selection.top, width, selection.bottom + distance});
    }

private:
    wsnip::Image compose(int offset, int rows) const {
        wsnip::Image frame(width, rows);
        for (int y = 0; y < rows; ++y) {
            const int footer_start = rows - bar;
            const auto* source = y < bar ? header_.row(y) : y >= footer_start ? footer_.row(y - footer_start)
                                                                           : page_.row(offset + y - bar);
            std::copy_n(source, width, frame.row(y));
        }
        return frame;
    }

    wsnip::Image page_ = article(width, 900, 61);
    wsnip::Image header_ = article(width, bar, 671);
    wsnip::Image footer_ = article(width, bar, 749);
};
} // namespace scroll_fixture
