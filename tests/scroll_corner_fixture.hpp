#pragma once

#include "scroll_article_fixture.hpp"
#include <algorithm>
#include <array>

namespace scroll_fixture {
// An opaque floating card stays in the corner. The title bar stays at
// the page top, and the whole article can be recovered one step at a time.
struct CornerNoticePage {
    static constexpr int width = 384, height = 320, start = 0, end = 521, header = 28;
    static constexpr wsnip::Rect notice{230, 178, 374, 310};
    static constexpr std::array offsets{start, 69, 151, 227, 302, 380, 458, end};
    bool mirrored{};
    wsnip::Image text = article(width, height + end, 5197);

    wsnip::Image frame(int pos) const { return expected(pos, pos); }
    wsnip::Image expected(int first, int last) const {
        auto result = text.crop({0, first, width, last + height});
        std::copy_n(text.row(0), width * header, result.row(0));
        std::fill_n(result.row(header - 1), width, 0xff585454u);
        for (int y = notice.top; y < notice.bottom; ++y) {
            auto* row = result.row(y + last - first);
            std::fill(row + notice.left, row + notice.right, 0xff242125u);
            if (y <= notice.top + 10 || y + 10 >= notice.bottom || y % 14 >= 7) continue;
            for (int x = notice.left + 12; x < notice.right - 12; ++x)
                if ((x * 7 + y / 14) % 13 < 5) row[x] = 0xffe2e3e5u;
        }
        if (mirrored) result.flip_horizontal();
        return result;
    }
};

struct CornerCrop : CornerNoticePage {
    wsnip::Rect crop;
    CornerCrop(bool mirror, int top)
        : CornerNoticePage{mirror}, crop{0, top, width, top + 144} {}
    wsnip::Image expected(int first, int last) const {
        return CornerNoticePage::expected(first, last).crop({0, crop.top, width, crop.bottom + last - first});
    }
};
} // namespace scroll_fixture
