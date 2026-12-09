#pragma once

#include "core/image.hpp"

#include <optional>

namespace wsnip {

struct PixelMeasure {
    Point origin;
    Rect bounds;
    bool hit_left{}, hit_right{}, hit_top{}, hit_bottom{};
    bool operator==(const PixelMeasure&) const = default;
};

// Measure the continuous pixel span around the cursor within a single display.
std::optional<PixelMeasure> measure_pixels(const Image& image, Rect display, Point cursor);

} // namespace wsnip
