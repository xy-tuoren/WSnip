#pragma once

#include "core/geometry.hpp"

#include <cmath>

namespace wsnip {

// All coordinates are physical pixels, including on a scaled Windows display.
class InspectionViewport {
public:
    void load(Point pixels) { pixels_ = pixels; fit(); }
    void resize(Rect stage) {
        const auto old_center = center();
        stage_ = stage;
        if (fitting_) fit();
        else pan({center().x - old_center.x, center().y - old_center.y});
    }
    void fit() {
        fitting_ = true;
        scale_ = fit_scale();
        origin_ = center();
        constrain();
    }
    void zoom(double scale, Point anchor) {
        if (frame().empty() || stage_.empty()) return;
        const auto old = frame();
        fitting_ = false;
        scale_ = std::clamp(scale, std::min(1.0 / 16, fit_scale()), 8.0);
        const auto size = drawn_size();
        origin_ = {anchor.x - project(anchor.x - old.left, old.width(), size.x),
                   anchor.y - project(anchor.y - old.top, old.height(), size.y)};
        constrain();
    }
    void pan(Point delta) {
        origin_.x += delta.x;
        origin_.y += delta.y;
        constrain();
    }
    double scale() const { return scale_; }
    Point center() const { return {stage_.left + stage_.width() / 2, stage_.top + stage_.height() / 2}; }
    Rect stage() const { return stage_; }
    Rect frame() const {
        if (pixels_.x <= 0 || pixels_.y <= 0 || stage_.empty()) return {};
        const auto size = drawn_size();
        return {origin_.x, origin_.y, origin_.x + size.x, origin_.y + size.y};
    }
    Rect visible_source() const {
        const auto image = frame();
        const auto visible = intersect(stage_, image);
        if (visible.empty()) return {};
        const auto edge = [](int offset, int drawn, int pixels, bool upper) {
            return static_cast<int>((static_cast<int64_t>(offset) * pixels + (upper ? drawn - 1 : 0)) / drawn);
        };
        return {edge(visible.left - image.left, image.width(), pixels_.x, false),
                edge(visible.top - image.top, image.height(), pixels_.y, false),
                edge(visible.right - image.left, image.width(), pixels_.x, true),
                edge(visible.bottom - image.top, image.height(), pixels_.y, true)};
    }
    Rect screen_rect(Rect source) const {
        const auto image = frame();
        if (image.empty() || source.empty()) return {};
        return {image.left + project(source.left, pixels_.x, image.width()),
                image.top + project(source.top, pixels_.y, image.height()),
                image.left + project(source.right, pixels_.x, image.width()),
                image.top + project(source.bottom, pixels_.y, image.height())};
    }
private:
    static int project(int offset, int from, int to) {
        return static_cast<int>(std::lround(static_cast<double>(offset) * to / from));
    }
    double fit_scale() const {
        if (pixels_.x <= 0 || pixels_.y <= 0 || stage_.empty()) return 1;
        return std::min({1.0, static_cast<double>(stage_.width()) / pixels_.x,
                         static_cast<double>(stage_.height()) / pixels_.y});
    }
    Point drawn_size() const {
        return {std::max(1, static_cast<int>(std::lround(pixels_.x * scale_))),
                std::max(1, static_cast<int>(std::lround(pixels_.y * scale_)))};
    }
    void constrain() {
        if (stage_.empty()) return;
        const auto axis = [](int at, int start, int space, int length) {
            return length <= space ? start + (space - length) / 2 : std::clamp(at, start + space - length, start);
        };
        const auto size = drawn_size();
        origin_ = {axis(origin_.x, stage_.left, stage_.width(), size.x), axis(origin_.y, stage_.top, stage_.height(), size.y)};
    }
    Point pixels_{}, origin_{};
    Rect stage_{};
    double scale_{1};
    bool fitting_{true};
};

} // namespace wsnip
