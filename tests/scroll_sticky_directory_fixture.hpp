#pragma once

#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
// One sidebar is fixed from the start. The opposite one scrolls with the document until it reaches the top.
struct StickyDirectoryPage {
    static constexpr int width = 320, height = 220, length = 1290, header = 113, left = 69, right = 244;
    wsnip::Image page = article(width, length, 653);
    wsnip::Image menu = article(width, height, 3389);

    StickyDirectoryPage() {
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
        return image;
    }
    wsnip::Image expected() const {
        auto image = page;
        for (int y = 0; y < height; ++y) {
            std::copy_n(menu.row(y), left, image.row(y));
            std::copy_n(menu.row(y) + right, width - right, image.row(y + header) + right);
        }
        return image;
    }
};
} // namespace scroll_fixture
