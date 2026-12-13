#pragma once

#include "scroll_article_fixture.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace scroll_fixture {
// A documentation page scrolls normally until its breadcrumb bar and
// both navigation columns reach the top during the same wheel step.
struct StickyHeaderPage {
    static constexpr int width = 320, height = 560, left = 64, right = 252;
    static constexpr int start = 0, before = 58, stop = before + 22, bar = 76, crossing = before + 80, end = crossing + 170;
    static constexpr std::array offsets{start, before, crossing, crossing + 92, end};
    static constexpr uint32_t paper = 0xffe8e9e7u;
    wsnip::Image article{width, height + end, paper};

    bool highlight{};
    static void paint_link(wsnip::Image& image, int origin, bool active) {
        const uint32_t ink = 0xff16191cu, fill = active ? 0xff83c4eeu : paper;
        for (int y = 104; y < 136; ++y) {
            auto* row = image.row(y + origin);
            std::fill_n(row + 20, 40, fill);
            std::fill_n(row + 20, 2, active ? 0xff00448bu : 0xff9a9c9bu);
            if (y < 112 || y >= 127) continue;
            for (int x : {26, 35, 44, 50}) {
                const int first = x + y % 3;
                std::fill_n(row + first, 3, ink);
                row[first + 3] = 0xff000000u | (((ink & 0xfefefeu) + (fill & 0xfefefeu)) >> 1);
            }
        }
    }
    explicit StickyHeaderPage(bool active = false) : highlight(active) {
        for (int y = 0; y < article.height(); ++y) {
            auto* row = article.row(y);
            for (int x = 0; x < width; ++x) {
                const bool menu = x < left || x >= right;
                if (menu && (y >= height + stop || y % 19 >= 8)) continue;
                row[x] = 0xff000000u | ((0x1ac9c7u * y + 0x6c4fu * x) & 0xffffffu);
            }
        }
        for (int y = stop + bar - 2; y < stop + bar; ++y) std::fill_n(article.row(y), width, 0xff585459u);
        if (highlight) paint_link(article, stop, false);
    }

    wsnip::Image frame(int offset) const {
        auto view = article.crop({0, offset, width, height + offset});
        if (offset <= stop) return view;
        for (int y = 0; y < height; ++y) {
            auto* row = view.row(y);
            const auto* source = article.row(stop + y);
            std::copy_n(source, y < bar ? width : left, row);
            if (y >= bar) std::copy_n(source + right, width - right, row + right);
        }
        if (highlight) paint_link(view, 0, true);
        return view;
    }

    wsnip::Image expected(int first, int last) const { return article.crop({0, first, width, height + last}); }
};

// Start with the selection cutting through the breadcrumb bar.
// The page unpins both directories, then crosses the same rows again.
struct ClippedHeaderPage : StickyHeaderPage {
    static constexpr int start = end;
    const wsnip::Rect selection;
    static constexpr std::array offsets{start, 276, 244, 214, 110, before, 0, before, 110, 214, end};
    bool mirror{};
    explicit ClippedHeaderPage(bool active, bool mirrored = false, int top = 60)
        : StickyHeaderPage(active), selection{0, top, width, top + 120}, mirror(mirrored) {}

    wsnip::Image frame(int offset) const {
        auto result = StickyHeaderPage::frame(offset);
        if (mirror) result.flip_horizontal();
        return result;
    }

    wsnip::Image expected(int first, int last) const {
        auto result = article.crop({0, selection.top + first, width, selection.bottom + last});
        // Both columns retain one copy of the first pinned view.
        const auto pinned = StickyHeaderPage::frame(start);
        for (int y = std::max(stop + bar, selection.top + first); y < selection.bottom + last; ++y) {
            auto* row = result.row(y - first - selection.top);
            for (const auto& [l, r] : {std::pair{0, left}, std::pair{right, width}}) {
                if (y < stop + selection.bottom) std::copy_n(pinned.row(y - stop) + l, r - l, row + l);
                else std::fill(row + l, row + r, paper);
            }
        }
        if (mirror) result.flip_horizontal();
        return result;
    }
};

// Both directories are already pinned when the capture starts mid-page.
// On the way to the top each follows the article from a different row.
struct ReleasedDirectories {
    static constexpr int width = 320, height = 560, columns = 60;
    static constexpr int start = 570, pinned = 350, crossing = 124, end = 700;
    static constexpr int left_head = 182, right_head = 284;
    static constexpr std::array offsets{start, pinned, 220, crossing, 0, crossing, 220, pinned, start, end};
    static constexpr wsnip::Rect selection{0, 220, width, 340};
    static constexpr uint32_t paper = 0xfff2f5f8u;
    wsnip::Image document{width, height + end, paper};

    ReleasedDirectories() {
        for (int y = 0; y < document.height(); ++y) {
            auto* row = document.row(y);
            for (int x = columns; x < width - columns; ++x)
                row[x] = 0xff000000u | ((0x6f6badu * y + 0x1675u * x) & 0xffffffu);
            for (bool right : {false, true}) {
                const int line = y - (right ? right_head : left_head);
                if (line < 0 || line % 20 < 3 || line % 20 >= 11) continue;
                for (int x = 9; x < columns; ++x)
                    row[right ? width - 1 - x : x] = 0xff000000u | ((0x8d521u * y + 0x3d9bu * x) & 0xffffffu);
            }
        }
    }

    wsnip::Image frame(int position) const {
        auto image = document.crop({0, position, width, position + height});
        for (int y = 0; y < height; ++y) {
            std::copy_n(document.row(y + std::min(position, left_head)), columns, image.row(y));
            std::copy_n(document.row(y + std::min(position, right_head)) + width - columns,
                        columns, image.row(y) + width - columns);
        }
        return image;
    }

    wsnip::Image expected(int first, int last) const {
        auto result = document.crop({0, selection.top + first, width, selection.bottom + last});
        for (int y = 0; y < result.height(); ++y) {
            if (first + y >= left_head + selection.height()) std::fill_n(result.row(y), columns, paper);
            if (first + y >= right_head + selection.height()) std::fill_n(result.row(y) + width - columns, columns, paper);
        }
        return result;
    }
};

// The sidebar reaches its fixed position during a fling longer than the crop.
struct FirstFlingDirectory {
    static constexpr int width = 320, height = 560, edge = 80, lag = 46, jump = 232, next = 166;
    static constexpr int end = jump + next;
    static constexpr wsnip::Rect selected{0, 228, width, 332};
    static constexpr uint32_t background = 0xffedededu;
    wsnip::Image page{width, height + jump + next, background};
    FirstFlingDirectory() {
        for (int y = 0; y < page.height(); ++y) {
            for (int x = edge; x < width; ++x)
                page.row(y)[x] = 0xff000000u | ((0x10ad37u * y + 0x6c4fu * x) & 0xffffffu);
            if (y % 21 < 7) for (int x = 15; x < edge; ++x)
                page.row(y)[x] = 0xff000000u | ((0xa5b7u * y + 0x6d5u * x) & 0xffffffu);
        }
    }
    wsnip::Image frame(int position) const { return frame(position, std::min(position, lag)); }
    wsnip::Image frame(int position, int rail) const {
        auto result = page.crop({0, position, width, position + height});
        for (int y = 0; y < height; ++y) std::copy_n(page.row(y + rail), edge, result.row(y));
        return result;
    }
    wsnip::Image expected() const {
        auto result = page.crop({0, selected.top, width, selected.bottom + jump + next});
        for (int y = selected.height(); y < result.height(); ++y) std::fill_n(result.row(y), edge, background);
        return result;
    }
};


// The leading link loses its bold face and the next link gains it.
// The line boxes never move. Preserve the first visible table of contents.
struct HighlightDirectory {
    static constexpr int width = FirstFlingDirectory::width, height = FirstFlingDirectory::height;
    static constexpr int edge = FirstFlingDirectory::edge, jump = FirstFlingDirectory::jump;
    static constexpr int end = FirstFlingDirectory::end;
    static constexpr auto selected = FirstFlingDirectory::selected;
    static constexpr auto paper = FirstFlingDirectory::background;
    static constexpr uint32_t active = 0xff232421u, normal = 0xff2d62bbu;
    FirstFlingDirectory source;

    wsnip::Image frame(int offset) const {
        auto image = source.frame(offset, 0);
        for (int y = selected.top; y < selected.bottom; ++y) {
            auto* row = image.row(y);
            std::fill_n(row, edge, paper);
            const int line = y - selected.top;
            if (line < 12 || line >= 76 || (line - 12) % 52 >= 12) continue;
            const bool second = line >= 64;
            const bool bold = (offset == end) == second;
            const auto color = bold ? active : normal;
            const auto tint = ((paper & 0xfefefefeu) >> 1) + ((color & 0xfefefefeu) >> 1) + 0x01000000u;
            for (int x = 12; x < (second ? 50 : 68); x += 8) {
                const int start = x + line % 3;
                std::fill_n(row + start, bold ? 4 : 3, color);
                row[start + (bold ? 4 : 3)] = tint;
            }
        }
        return image;
    }

    wsnip::Image expected() const {
        auto output = source.expected();
        const auto original = frame(0);
        for (int y = 0; y < selected.height(); ++y)
            std::copy_n(original.row(selected.top + y), edge, output.row(y));
        return output;
    }
};

// One sidebar is fixed from the start. The opposite one scrolls with the document until it reaches the top.
struct StickyDirectoryPage {
    static constexpr int width = 320, height = 220, length = 1290, header = 113, left = 69, right = 244;
    static constexpr wsnip::Rect button{266, 172, 296, 198};
    bool floating_button;
    wsnip::Image page = article(width, length, 653);
    wsnip::Image menu = article(width, height, 3389);

    explicit StickyDirectoryPage(bool with_button = false) : floating_button(with_button) {
        for (int y = 0; y < length; ++y) {
            std::fill_n(page.row(y), left, 0xfff7f4e8u);
            std::fill_n(page.row(y) + right, width - right, 0xfff7f4e8u);
        }
    }
    wsnip::Image frame(int offset) const {
        auto image = page.crop({0, offset, width, offset + height});
        for (int y = 0; y < height; ++y) {
            std::copy_n(menu.row(y), left, image.row(y));
            const int line = y + offset - std::max(header, offset);
            if (line >= 0 && line < height) std::copy_n(menu.row(line) + right, width - right, image.row(y) + right);
        }
        if (floating_button) {
            for (int y = button.top; y < button.bottom; ++y) {
                std::fill_n(image.row(y) + button.left, button.width(), 0xff403c3cu);
                if (y >= 180 && y < 190) std::fill_n(image.row(y) + 278, 6, 0xffecececu);
            }
        }
        return image;
    }
    wsnip::Image expected(int wheel_step = 41) const {
        auto image = page;
        for (int y = 0; y < height; ++y) {
            std::copy_n(menu.row(y), left, image.row(y));
            std::copy_n(menu.row(y) + right, width - right, image.row(y + header) + right);
        }
        if (floating_button) {
            // The settled button covers these menu rows. Check whether any pre-stick viewport saw them.
            for (int y = button.top; y < button.bottom; ++y) {
                bool seen = false;
                for (int scroll = 0; scroll < header; scroll += wheel_step) {
                    const int screen_y = header + y - scroll;
                    if (screen_y >= button.bottom && screen_y < height) seen = true;
                }
                if (!seen) std::copy_n(page.row(header + y) + button.left, button.width(), image.row(header + y) + button.left);
            }
        }
        return image;
    }
};
} // namespace scroll_fixture
