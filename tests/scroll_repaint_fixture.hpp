#pragma once

#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
// A short crop in a scrolling window, with a stationary toolbar and
// composer. The row marker makes even a missing blank line visible.
struct RepaintPage {
    static constexpr int w = 320, h = 560, top = 70, bottom = 492, start = 978, end = 300;
    static constexpr wsnip::Rect crop{0, 214, w, 298};
    wsnip::Image text = article(w, start + end + bottom - top, 1337);
    wsnip::Image tools = article(w, h + 64, 7653);

    explicit RepaintPage(bool mark_rows = true) {
        if (!mark_rows) return;
        for (int y = 0; y < text.height(); ++y) text.row(y)[4] = 0xff000000u | (0x31c5u * (y + 1));
    }

    wsnip::Image frame(int offset) const {
        wsnip::Image image(w, h, 0xff526070);
        for (int y = top; y < bottom && start + offset + y - top < text.height(); ++y)
            std::copy_n(text.row(start + offset + y - top), w, image.row(y));
        for (int y = 8; y < h - 8; ++y) if (y < top - 8 || y >= bottom + 8)
            std::copy_n(tools.row(y), w - 48, image.row(y) + 24);
        return image;
    }

    wsnip::Image delayed(int offset, int lag, wsnip::Rect patch) const {
        auto result = frame(offset);
        for (int y = patch.top; y < patch.bottom; ++y)
            std::copy_n(text.row(start + offset + y - top - lag) + patch.left, patch.width(), result.row(y) + patch.left);
        return result;
    }

    wsnip::Image outline(int center, int border, int sides) const {
        auto view = frame(center);
        const auto next = frame(border);
        for (int y = crop.top - 3; y < crop.bottom + 3; ++y) {
            if (y <= crop.top || y + 1 >= crop.bottom) std::copy_n(next.row(y), w, view.row(y));
            else if (sides) for (int x : {0, w - sides}) std::copy_n(next.row(y) + x, sides, view.row(y) + x);
        }
        return view;
    }

    wsnip::Image expected() const {
        return text.crop({0, start + crop.top - top, w, text.height()});
    }
};
} // namespace scroll_fixture
