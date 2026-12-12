#pragma once

#include "scroll_article_fixture.hpp"

namespace scroll_fixture {
inline wsnip::Image insert_ad(const wsnip::Image& page, int top, int rows) {
    wsnip::Image changed(page.width(), page.height() + rows, 0xffffffff);
    std::copy_n(page.row(0), page.width() * top, changed.row(0));
    std::copy_n(page.row(top), page.width() * (page.height() - top), changed.row(top + rows));
    return changed;
}

// Variable strokes within each line. In a release list, successive cards
// share the first block but the rest of each version is distinct.
inline wsnip::Image wrapped_text(int width, int height, unsigned seed, bool cards = false) {
    const auto text = article(width, height, seed);
    auto page = text;
    for (int y = 0; y < height; ++y) {
        const int row = cards && y / 17 % 26 < 10 ? y % (17 * 26) : y;
        for (int x = 6; x < width - 16; ++x) {
            if (text.row(row)[x] == 0xfff7f4e8) continue;
            const unsigned noise = (17u + row / 17 * 7471 + x / 7 * 553u) * 2654435761u;
            page.row(y)[x] = (noise >> ((x + row % 17) % 19)) & 3 ? 0xff222222u : 0xffffffffu;
        }
    }
    return page;
}

struct ReflowPage {
    static constexpr int width = 288, height = 560;
    wsnip::Image page = wrapped_text(width, 2400, 2734);
    static wsnip::Rect selection(int length) { return {0, (height - length) / 2, width, (height + length) / 2}; }

    wsnip::Image frame(int position, bool wrapped) const {
        auto image = page.crop({0, position, width, position + height});
        if (!wrapped) return image;
        for (int y = 0; y < height; ++y) std::fill_n(image.row(y) + width - 15, 15, 0xffd6d8da);
        for (int y : {108, 262, 401}) for (int j = 0; j < 21; ++j) {
            auto row = image.row(y + j) + y % 133 + 14;
            std::fill_n(row, 120, 0xffffffff);
            if (j >= 4 && j <= 9) std::fill_n(row + 14, 64, 0xff505356);
        }
        return image;
    }

    // Old text remains untouched. Each subsequent step supplies only
    // the new rows visible at the advancing end of the selection.
    wsnip::Image expected(int start, int sign, wsnip::Rect crop) const {
        auto box = crop.offset(0, start);
        if (sign < 0) box.top -= 400;
        else box.bottom += 400;
        wsnip::Image result(width, box.height() + 132);
        const auto initial = page.crop(box);
        std::copy(initial.pixels().begin(), initial.pixels().end(), result.row(sign > 0 ? 0 : 132));
        int distance = 400;
        for (int step : {70, 12, 50}) {
            distance += step;
            const auto added = frame(start + sign * distance, true);
            const int target = sign > 0 ? crop.height() + distance - step : 532 - distance;
            std::copy_n(added.row(sign > 0 ? crop.bottom - step : crop.top), width * step, result.row(target));
        }
        return result;
    }
};
} // namespace scroll_fixture
