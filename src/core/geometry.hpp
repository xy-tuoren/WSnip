#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace wsnip {

struct Point {
    int x{};
    int y{};
    constexpr bool operator==(const Point&) const = default;
};

// Half-open physical pixel rectangle. Virtual desktop coordinates can be negative.
struct Rect {
    int left{};
    int top{};
    int right{};
    int bottom{};

    constexpr int width() const { return right - left; }
    constexpr int height() const { return bottom - top; }
    constexpr bool empty() const { return right <= left || bottom <= top; }
    constexpr bool contains(Point p) const {
        return p.x >= left && p.x < right && p.y >= top && p.y < bottom;
    }
    constexpr Rect offset(int dx, int dy) const {
        return {left + dx, top + dy, right + dx, bottom + dy};
    }
    constexpr Rect inflated(int amount) const {
        return {left - amount, top - amount, right + amount, bottom + amount};
    }
    constexpr bool operator==(const Rect&) const = default;
};

constexpr Rect intersect(Rect a, Rect b) {
    Rect r{std::max(a.left, b.left), std::max(a.top, b.top),
           std::min(a.right, b.right), std::min(a.bottom, b.bottom)};
    return r.empty() ? Rect{} : r;
}

constexpr Rect unite(Rect a, Rect b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return {std::min(a.left, b.left), std::min(a.top, b.top),
            std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
}

constexpr Rect between(Point a, Point b) {
    return {std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
}

constexpr Rect move_inside(Rect r, Point delta, Rect limit) {
    if (r.empty() || limit.empty()) return {};
    const int x = std::clamp(r.left + delta.x, limit.left, std::max(limit.left, limit.right - r.width()));
    const int y = std::clamp(r.top + delta.y, limit.top, std::max(limit.top, limit.bottom - r.height()));
    return intersect(r.offset(x - r.left, y - r.top), limit);
}

enum class Handle { None, NW, N, NE, E, SE, S, SW, W };
inline constexpr std::array handles{Handle::NW, Handle::N, Handle::NE, Handle::E,
                                    Handle::SE, Handle::S, Handle::SW, Handle::W};

constexpr Point handle_point(Rect r, Handle h) {
    const int mid_x = r.left + r.width() / 2;
    const int mid_y = r.top + r.height() / 2;
    switch (h) {
    case Handle::NW: return {r.left, r.top};
    case Handle::N: return {mid_x, r.top};
    case Handle::NE: return {r.right, r.top};
    case Handle::E: return {r.right, mid_y};
    case Handle::SE: return {r.right, r.bottom};
    case Handle::S: return {mid_x, r.bottom};
    case Handle::SW: return {r.left, r.bottom};
    case Handle::W: return {r.left, mid_y};
    default: return {mid_x, mid_y};
    }
}

constexpr Handle hit_handle(Rect r, Point p, int tolerance) {
    if (r.empty()) return Handle::None;
    Handle closest = Handle::None;
    int best = 2 * tolerance * tolerance + 1;
    for (auto h : handles) {
        const auto center = handle_point(r, h);
        const int dx = p.x - center.x;
        const int dy = p.y - center.y;
        if (dx > tolerance || dx < -tolerance || dy > tolerance || dy < -tolerance) continue;
        const int distance = dx * dx + dy * dy;
        if (distance < best) {
            closest = h;
            best = distance;
        }
    }
    return closest;
}

constexpr Rect resize(Rect r, Handle h, Point p, Rect limit) {
    if (r.empty() || limit.empty()) return {};
    if (h == Handle::NW || h == Handle::W || h == Handle::SW)
        r.left = std::clamp(p.x, limit.left, r.right - 1);
    if (h == Handle::NE || h == Handle::E || h == Handle::SE)
        r.right = std::clamp(p.x, r.left + 1, limit.right);
    if (h == Handle::NW || h == Handle::N || h == Handle::NE)
        r.top = std::clamp(p.y, limit.top, r.bottom - 1);
    if (h == Handle::SW || h == Handle::S || h == Handle::SE)
        r.bottom = std::clamp(p.y, r.top + 1, limit.bottom);
    return r;
}

} // namespace wsnip
