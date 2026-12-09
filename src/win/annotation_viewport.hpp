#pragma once

#include "core/geometry.hpp"

namespace wsnip::win {

struct AnnotationViewport {
    Rect frame;
    Rect visible;
    Rect source;
    int position{};
    int length{};
    int page{};
};

inline AnnotationViewport layout_annotation_viewport(Rect stage, Point image, bool vertical, int position) {
    if (stage.empty() || image.x <= 0 || image.y <= 0) return {};
    const int cross = vertical ? image.x : image.y;
    const int fitted = std::min(cross, vertical ? stage.width() : stage.height());
    const int original = vertical ? image.y : image.x;
    const int length = std::max(1, static_cast<int>((static_cast<int64_t>(original) * fitted + cross / 2) / cross));
    const int page = vertical ? stage.height() : stage.width();
    position = std::clamp(position, 0, std::max(0, length - page));
    const int width = vertical ? fitted : length;
    const int height = vertical ? length : fitted;
    const int left = stage.left + std::max(0, (stage.width() - width) / 2) - (vertical ? 0 : position);
    const int top = stage.top + std::max(0, (stage.height() - height) / 2) - (vertical ? position : 0);
    const Rect frame{left, top, left + width, top + height};
    const auto view = intersect(frame, stage);
    const auto floor_edge = [](int value, int drawn, int pixels) {
        return static_cast<int>(static_cast<int64_t>(value) * pixels / drawn);
    };
    const auto ceil_edge = [](int value, int drawn, int pixels) {
        return static_cast<int>((static_cast<int64_t>(value) * pixels + drawn - 1) / drawn);
    };
    // Keep neighboring pixels available to the interpolator when the image is reduced.
    const Rect source{floor_edge(view.left - left, width, image.x), floor_edge(view.top - top, height, image.y),
        ceil_edge(view.right - left, width, image.x), ceil_edge(view.bottom - top, height, image.y)};
    return {frame, view, intersect(source.inflated(1), {0, 0, image.x, image.y}), position, length, page};
}

} // namespace wsnip::win
