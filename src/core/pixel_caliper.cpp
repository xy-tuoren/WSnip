#include "core/pixel_caliper.hpp"

#include <cstdlib>

namespace wsnip {
namespace {
int color_distance(uint32_t a, uint32_t b) {
    const auto channel = [&](unsigned shift) {
        return std::abs(static_cast<int>((a >> shift) & 0xff) - static_cast<int>((b >> shift) & 0xff));
    };
    return channel(16) + channel(8) + channel(0);
}
} // namespace

std::optional<PixelMeasure> measure_pixels(const Image& image, Rect display, Point cursor) {
    display = intersect(display, image.bounds());
    if (!display.contains(cursor)) return {};
    const auto origin = image.row(cursor.y)[cursor.x];
    const auto cast = [&](Point step, bool& hit) {
        auto point = cursor;
        auto previous = origin;
        for (;;) {
            const Point next{point.x + step.x, point.y + step.y};
            if (!display.contains(next)) return point;
            const auto color = image.row(next.y)[next.x];
            if (color_distance(color, origin) >= 26 || color_distance(color, previous) >= 22) {
                hit = true;
                return point;
            }
            point = next;
            previous = color;
        }
    };
    PixelMeasure result{cursor, {}};
    result.bounds.left = cast({-1, 0}, result.hit_left).x;
    result.bounds.right = cast({1, 0}, result.hit_right).x + 1;
    result.bounds.top = cast({0, -1}, result.hit_top).y;
    result.bounds.bottom = cast({0, 1}, result.hit_bottom).y + 1;
    return result;
}

} // namespace wsnip
