#pragma once

#include "core/geometry.hpp"

#include <windows.h>
#include <cmath>

namespace wsnip::win {

inline Point pin_original_size(Point pixels, int source_dpi, int display_dpi) {
    if (pixels.x < 1 || pixels.y < 1 || display_dpi < 1) return {};
    // A bitmap without one known display scale is shown pixel-for-pixel at 100%.
    if (source_dpi <= 0) return pixels;
    return {std::max(1, MulDiv(pixels.x, display_dpi, source_dpi)),
            std::max(1, MulDiv(pixels.y, display_dpi, source_dpi))};
}

inline Rect fitted_pin_frame(Point original, Rect work, int dpi) {
    if (work.empty() || original.x < 1 || original.y < 1 || dpi < 1) return {};
    // MSnip reserves space for the floating tools on both sides of the pin.
    const int minimum = MulDiv(80, dpi, 96);
    const int room_x = std::min(work.width(), std::max(minimum, work.width() - MulDiv(72, dpi, 96)));
    const int room_y = std::min(work.height(), std::max(minimum, work.height() - MulDiv(104, dpi, 96)));
    const auto scale = std::min({1.0, double(room_x) / original.x, double(room_y) / original.y});
    const int width = std::max(1, static_cast<int>(std::lround(original.x * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(original.y * scale)));
    const int left = work.left + (work.width() - width) / 2;
    const int top = work.top + (work.height() - height) / 2;
    return {left, top, left + width, top + height};
}

inline Rect cropped_pin_frame(Rect frame, Point source, Rect crop) {
    crop = intersect(crop, {0, 0, source.x, source.y});
    if (frame.empty() || crop.empty()) return {};
    const auto x = [&](int edge) { return frame.left + MulDiv(edge, frame.width(), source.x); };
    const auto y = [&](int edge) { return frame.top + MulDiv(edge, frame.height(), source.y); };
    const int left = std::min(frame.right - 1, x(crop.left));
    const int top = std::min(frame.bottom - 1, y(crop.top));
    return {left, top, std::max(left + 1, x(crop.right)), std::max(top + 1, y(crop.bottom))};
}

inline Rect rotated_pin_frame(Rect frame, Point rotated_original, Rect work, int dpi) {
    if (frame.empty()) return {};
    Point size{frame.height(), frame.width()};
    if (!work.empty() && (size.x > work.width() - MulDiv(24, dpi, 96) || size.y > work.height() - MulDiv(48, dpi, 96))) {
        const auto fit = fitted_pin_frame(rotated_original, work, dpi);
        if (!fit.empty()) size = {fit.width(), fit.height()};
    }
    const int left = frame.left + (frame.width() - size.x) / 2;
    const int top = frame.top + (frame.height() - size.y) / 2;
    return {left, top, left + size.x, top + size.y};
}

inline Rect resize_pin_at(Rect current, Point size, Point pointer) {
    if (current.empty() || size.x < 1 || size.y < 1) return {};
    int left = current.left + (current.width() - size.x) / 2;
    int top = current.top + (current.height() - size.y) / 2;
    if (current.contains(pointer)) {
        left = pointer.x - MulDiv(pointer.x - current.left, size.x, current.width());
        top = pointer.y - MulDiv(pointer.y - current.top, size.y, current.height());
    }
    return {left, top, left + size.x, top + size.y};
}

inline Rect move_pin_at(Rect start, Point grabbed, Point pointer, Point size) {
    if (start.empty() || size.x < 1 || size.y < 1) return {};
    // The handle on the floating toolbar is outside the image and still anchors the move.
    const int left = pointer.x - MulDiv(grabbed.x - start.left, size.x, start.width());
    const int top = pointer.y - MulDiv(grabbed.y - start.top, size.y, start.height());
    return {left, top, left + size.x, top + size.y};
}

} // namespace wsnip::win
