#pragma once

#include "scroll_reflow_fixture.hpp"

namespace scroll_fixture {
// A control that can stretch the article beyond its scroll range without
// moving its scrollbar thumb any farther. All coordinates are pixels.
struct ReboundPage {
    static constexpr int w = 320, h = 560, end = 540, thumb = 114;
    static constexpr uint32_t paper = 0xfff7f4e8, track = 0xff343434, handle = 0xff888888;
    bool down;
    int dpi;
    wsnip::Image page = wrapped_text(w, h + end, 2314);
    int scaled(int n) const { return (n * dpi + 48) / 96; }
    int row(int y) const { return down ? y : h - 1 - y; }
    int remaining(int pos) const { return std::max(0, end - pos) * thumb / h; }
    wsnip::Image frame(int pos, int inset = -1, int border = 0) const {
        wsnip::Image image(w, h, paper);
        const int top = scaled(3) + (inset < 0 ? remaining(pos) : inset);
        for (int y = 0; y < h; ++y) {
            const int source = down ? pos + y : end - pos + row(y);
            auto* dest = image.row(row(y));
            if (source >= 0 && source < page.height()) std::copy_n(page.row(source), w, dest);
            std::fill_n(dest, border, 0xff515354);
            std::fill_n(dest + w - scaled(15), scaled(15), track);
            if (h - 1 - y >= top && h - 1 - y < top + thumb)
                std::fill_n(dest + w - scaled(11), scaled(8), handle);
        }
        return image;
    }
};
} // namespace scroll_fixture
