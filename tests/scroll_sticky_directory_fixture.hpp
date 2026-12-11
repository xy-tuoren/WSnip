#pragma once

#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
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
