#include "core/clip_crop.hpp"

#include <cmath>

namespace wsnip {
namespace {
Point aspect_step(Point aspect, bool even) {
    return {aspect.x * (even ? 2 : 1), aspect.y * (even ? 2 : 1)};
}

int aspect_capacity(Point room, Point step) {
    return std::min(room.x / step.x, room.y / step.y);
}
} // namespace

Rect clip_crop_rect(Point size, Rect requested, bool even) {
    auto crop = intersect({0, 0, size.x, size.y}, requested);
    if (even) {
        crop.right -= crop.width() % 2;
        crop.bottom -= crop.height() % 2;
    }
    return crop.empty() ? Rect{} : crop;
}

Rect centered_clip_crop(Point size, Point aspect, bool even) {
    if (aspect.x <= 0 || aspect.y <= 0) return clip_crop_rect(size, {0, 0, size.x, size.y}, even);
    const auto step = aspect_step(aspect, even);
    const auto units = aspect_capacity(size, step);
    if (units < 1) return {};
    const Point extent{step.x * units, step.y * units};
    const Point start{(size.x - extent.x) / 2, (size.y - extent.y) / 2};
    return {start.x, start.y, start.x + extent.x, start.y + extent.y};
}

Rect resize_clip_crop(Point size, Rect initial, Handle handle, Point delta, Point aspect, bool even) {
    const Rect bounds{0, 0, size.x, size.y};
    if (handle == Handle::None) return move_inside(initial, delta, bounds);
    const bool left = handle == Handle::NW || handle == Handle::SW || handle == Handle::W;
    const bool right = handle == Handle::NE || handle == Handle::SE || handle == Handle::E;
    const bool top = handle == Handle::NW || handle == Handle::NE || handle == Handle::N;
    const bool bottom = handle == Handle::SW || handle == Handle::SE || handle == Handle::S;
    const auto center = handle_point(initial, Handle::None);
    const Point room{left ? initial.right : right ? size.x - initial.left : size.x,
                     top ? initial.bottom : bottom ? size.y - initial.top : size.y};
    const Point requested{initial.width() + (left ? -delta.x : right ? delta.x : 0),
                          initial.height() + (top ? -delta.y : bottom ? delta.y : 0)};
    Point extent{};
    if (aspect.x > 0 && aspect.y > 0) {
        const auto step = aspect_step(aspect, even);
        const auto max_units = aspect_capacity(room, step);
        if (max_units < 1) return initial;
        const auto x_units = static_cast<double>(delta.x) / step.x;
        const auto y_units = static_cast<double>(delta.y) / step.y;
        const bool by_width = (left || right) && (!(top || bottom) || std::abs(x_units) >= std::abs(y_units));
        const auto units = std::clamp(static_cast<int>(std::lround(by_width ?
            static_cast<double>(requested.x) / step.x : static_cast<double>(requested.y) / step.y)), 1, max_units);
        extent = {units * step.x, units * step.y};
    } else {
        const int step = even ? 2 : 1;
        if (room.x < step || room.y < step) return initial;
        extent = {std::clamp(requested.x, step, room.x) / step * step,
                  std::clamp(requested.y, step, room.y) / step * step};
    }
    const auto x = left ? initial.right - extent.x : right ? initial.left :
        std::clamp(center.x - extent.x / 2, 0, size.x - extent.x);
    const auto y = top ? initial.bottom - extent.y : bottom ? initial.top :
        std::clamp(center.y - extent.y / 2, 0, size.y - extent.y);
    return {x, y, x + extent.x, y + extent.y};
}

Rect draw_clip_crop(Point size, Point anchor, Point cursor, Point aspect, bool even) {
    cursor = {std::clamp(cursor.x, 0, size.x), std::clamp(cursor.y, 0, size.y)};
    const auto area = between(anchor, cursor);
    if (aspect.x <= 0 || aspect.y <= 0) return clip_crop_rect(size, area, even);
    const auto step = aspect_step(aspect, even);
    const auto units = aspect_capacity({area.width(), area.height()}, step);
    if (units < 1) return {};
    const Point extent{step.x * units, step.y * units};
    const Point start{cursor.x < anchor.x ? anchor.x - extent.x : anchor.x,
                      cursor.y < anchor.y ? anchor.y - extent.y : anchor.y};
    return {start.x, start.y, start.x + extent.x, start.y + extent.y};
}

} // namespace wsnip
