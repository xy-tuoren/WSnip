#pragma once

#include "scroll_article_fixture.hpp"

#include <cstdlib>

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
inline wsnip::Image test_texture(int width, int height) {
    wsnip::Image page(width, height);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        page.row(y)[x] = 0xff000000u | ((x * 76349u + y * 55677u + (x ^ y) * 4787u) & 0xffffffu);
    return page;
}

// Scroll toward the top of a page. Only the first viewport is free
// of the faint shadow below the translucent toolbar.
struct FadingHeaderPage {
    static constexpr int width = 336, height = 384, bar = 64, shade = 14, start = 272, end = start;
    static constexpr int offsets[] = {180, 110, 101, 14, 0};

    explicit FadingHeaderPage(int sign) : sign_(sign) {
        for (auto& pixel : page_.pixels()) pixel = (pixel & 0x007f7f7fu) + 0xff303030u;
    }

    wsnip::Image frame(int offset) const {
        auto image = page_.crop({0, offset, width, offset + height});
        for (int y = 0; y < bar; ++y) {
            for (int x = 0; x < width; ++x) {
                auto& pixel = image.row(y)[x];
                pixel = y == bar - 1 ? 0xfffafafau : 0xffc0c0c0u + ((pixel >> 3) & 0x001f1f1fu);
            }
            if (y >= 6 && y < 35)
                for (int x : {8, 82, 166, 260}) std::fill_n(image.row(y) + x + y % 9, 32, 0xff234567u);
        }
        if (offset != start) for (int y = 0; y < shade; ++y)
            for (int x = 0; x < width; ++x)
                image.row(bar + y)[x] += sign_ * (y < 5 ? 0x020202 : 0x010101);
        return image;
    }

    wsnip::Image expected(int first, int last) const {
        auto whole = page_.crop({0, first, width, last + height});
        const auto leading = frame(first), initial = frame(start);
        for (int y = 0; y < bar; ++y) std::copy_n(initial.row(y), width, whole.row(y));
        for (int y = bar; y < bar + shade; ++y) std::copy_n(leading.row(y), width, whole.row(y));
        return whole;
    }

private:
    const int sign_;
    wsnip::Image page_ = test_texture(width, start + height);
};

// The stationary bar ends just outside the selection and has no divider.
// None of these controls belong in the exported pixels.
struct BorderlessBarPage {
    static constexpr int width = 320, height = 520, bar = 46, first_step = 244, travel = 379;
    const bool header, reverse;
    const wsnip::Rect selection;

    BorderlessBarPage(bool at_top, bool upward, bool centered = false)
        : header(at_top), reverse(upward),
          selection(centered ? wsnip::Rect{0, 212, width, 308} :
                    header ? wsnip::Rect{0, 58, width, 148} : wsnip::Rect{0, height - 148, width, height - 58}) {}
    int end() const { return travel; }
    int offset(int distance) const { return reverse ? travel - distance : distance; }
    wsnip::Image frame(int at) const {
        auto image = page.crop({0, at, width, height + at});
        for (int i = 0; i < bar; ++i) {
            auto* row = image.row(header ? i : height - 1 - i);
            std::fill_n(row, width, 0xffeeeeeeu);
            if (i >= 7 && i < 32) for (int x : {24, 88, 204})
                std::fill_n(row + x + i % 7, 14, 0xff353538u);
        }
        return image;
    }
    wsnip::Image expected(int distance) const {
        const int start = reverse ? travel - distance : 0;
        return page.crop({0, start + selection.top, width, start + selection.bottom + distance});
    }

private:
    const wsnip::Image page = test_texture(width, height + travel);
};

// A short crop includes 48 rows of chrome and only 96 rows of text.
// The page moves by more than either the text area or the whole selection.
struct ToolbarDirectoryPage {
    static constexpr int width = 320, height = 512, edge = 64, rail = 56, first_step = 206, travel = 341;
    static constexpr uint32_t paper = 0xffe4e7eau;
    const bool header, reverse, button;
    const wsnip::Rect selection;

    ToolbarDirectoryPage(bool at_top, bool upward, bool floating = false)
        : header(at_top), reverse(upward), button(floating),
          selection(header ? wsnip::Rect{0, 16, width, 160} : wsnip::Rect{0, height - 160, width, height - 16}) {}
    int first_row() const { return header ? edge : selection.top; }
    int last_row() const { return header ? selection.bottom : height - edge; }
    int offset(int distance) const { return reverse ? travel - distance : distance; }
    int end() const { return travel; }
    wsnip::Image frame(int position) const { return draw(position, 0); }
    wsnip::Image expected(int distance) const {
        return draw(reverse ? travel - distance : 0, distance).crop({0, selection.top, width, selection.bottom + distance});
    }

private:
    wsnip::Image draw(int position, int extra) const {
        auto image = page.crop({0, position, width, position + height + extra});
        for (int y = 0; y < image.height(); ++y) {
            if (header ? y < edge : y >= image.height() - edge) {
                std::fill_n(image.row(y), width, 0xff404a55u);
                continue;
            }
            // Only the body grows. Retain one copy of each stationary label.
            const int source = y < last_row() ? y : y - extra;
            for (int x : {0, width - rail}) {
                std::fill_n(image.row(y) + x, rail, paper);
                if (y >= last_row() && y < last_row() + extra) continue;
                if (button && x) {
                    const int distance = std::abs(source - (first_row() + last_row()) / 2);
                    if (distance < 44) {
                        const int pad = 8 + distance / 3;
                        std::fill_n(image.row(y) + x + pad, rail - 2 * pad, 0xff307be5u);
                    }
                    continue;
                }
                if (source % 16 >= 5 && source % 16 < 10)
                    std::copy_n(page.row(source) + x + 6, rail - 12, image.row(y) + x + 6);
            }
        }
        return image;
    }
    wsnip::Image page = test_texture(width, height + travel);
};
} // namespace scroll_fixture
