#pragma once

#include "core/geometry.hpp"

namespace wsnip::win {

inline constexpr int scroll_button_count = 10;

struct LongShotLayout {
    Rect controls;
    Rect preview;
    std::array<Rect, scroll_button_count> buttons{};
    Rect status;
    Rect thumb;
};

LongShotLayout layout_long_shot(Rect selection, Rect work, int dpi, bool horizontal);

} // namespace wsnip::win
