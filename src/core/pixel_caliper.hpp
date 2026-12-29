#pragma once

#include "core/image.hpp"

#include <array>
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

// Unlike a caliper the guides never read the image or stop at a color edge.
constexpr std::array<Rect, 2> crosshair_pixels(Rect display, Point cursor) {
    if (!display.contains(cursor)) return {};
    return {Rect{display.left, cursor.y, display.right, cursor.y + 1},
            Rect{cursor.x, display.top, cursor.x + 1, display.bottom}};
}

} // namespace wsnip
