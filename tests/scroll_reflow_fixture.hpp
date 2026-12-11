#pragma once

#include "core/image.hpp"

namespace scroll_fixture {
inline wsnip::Image insert_ad(const wsnip::Image& page, int top, int rows) {
    wsnip::Image changed(page.width(), page.height() + rows, 0xffffffff);
    std::copy_n(page.row(0), page.width() * top, changed.row(0));
    std::copy_n(page.row(top), page.width() * (page.height() - top), changed.row(top + rows));
    return changed;
}
} // namespace scroll_fixture
