#include "core/document.hpp"
#include "core/annotation_curve.hpp"

#include <cmath>

namespace wsnip {
namespace {
Point translated(Point p, Point delta) { return {p.x + delta.x, p.y + delta.y}; }

PointF to_point_f(Point p) { return {static_cast<float>(p.x), static_cast<float>(p.y)}; }

std::vector<PointF> mark_curve_polyline(const Mark& mark, int steps = 16) {
    if (mark.anchors.empty()) return {to_point_f(mark.from), to_point_f(mark.to)};
    std::vector<PointF> anchors_f;
    anchors_f.reserve(mark.anchors.size());
    for (const auto a : mark.anchors) anchors_f.push_back(to_point_f(a));
    return sample_curve_polyline(to_point_f(mark.from), to_point_f(mark.to), anchors_f, steps);
}

bool is_stroke(Tool tool) { return tool == Tool::Pen || tool == Tool::Highlight; }

float segment_distance_squared(Point p, Point a, Point b) {
    const float dx = static_cast<float>(b.x - a.x);
    const float dy = static_cast<float>(b.y - a.y);
    const float length = dx * dx + dy * dy;
    const float px = static_cast<float>(p.x - a.x);
    const float py = static_cast<float>(p.y - a.y);
    const float fraction = length > 0 ? std::clamp((px * dx + py * dy) / length, 0.0f, 1.0f) : 0.0f;
    const float x = px - fraction * dx;
    const float y = py - fraction * dy;
    return x * x + y * y;
}

bool stroke_hit(const std::vector<Point>& points, Point p, float radius) {
    if (points.empty()) return false;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto previous = i ? points[i - 1] : points[i];
        if (segment_distance_squared(p, previous, points[i]) <= radius * radius) return true;
    }
    return false;
}

bool hits_mark(const Mark& mark, Point p, int tolerance) {
    const auto bounds = mark.bounds();
    if (!bounds.inflated(tolerance).contains(p)) return false;
    if (is_stroke(mark.tool)) return stroke_hit(mark.path, p, mark.size + tolerance);
    if (mark.tool == Tool::Line || mark.tool == Tool::Arrow) {
        const float r = mark.size + static_cast<float>(tolerance);
        if (mark.anchors.empty()) return segment_distance_squared(p, mark.from, mark.to) <= r * r;
        const auto poly = mark_curve_polyline(mark, 12);
        return point_to_polyline_distance_sq(to_point_f(p), poly) <= r * r;
    }
    if (mark.tool == Tool::Rectangle) {
        if (mark.shape_style == ShapeStyle::Filled && bounds.contains(p)) return true;
        return std::min({std::abs(p.x - bounds.left), std::abs(p.x - bounds.right),
                         std::abs(p.y - bounds.top), std::abs(p.y - bounds.bottom)}) <= tolerance;
    }
    if (mark.tool == Tool::Ellipse && bounds.width() > tolerance && bounds.height() > tolerance) {
        const float rx = bounds.width() / 2.0f;
        const float ry = bounds.height() / 2.0f;
        const float dx = (p.x - bounds.left - rx) / rx;
        const float dy = (p.y - bounds.top - ry) / ry;
        const float norm = std::sqrt(dx * dx + dy * dy);
        if (mark.shape_style == ShapeStyle::Filled && norm <= 1.0f) return true;
        return std::abs(norm - 1.0f) * std::min(rx, ry) <= tolerance;
    }
    if (mark.tool == Tool::Text) {
        const Rect box = mark.text_box();
        if (box.inflated(tolerance).contains(p)) return true;
        if (mark.callout_tail && hit_callout_leader(p, box, *mark.callout_tail, static_cast<float>(tolerance))) return true;
        return false;
    }
    if (mark.tool == Tool::Number) {
        const float radius = static_cast<float>(std::max(10, static_cast<int>(mark.size)));
        const float dx = static_cast<float>(p.x - mark.from.x);
        const float dy = static_cast<float>(p.y - mark.from.y);
        if (dx * dx + dy * dy <= (radius + tolerance) * (radius + tolerance)) return true;
        if (mark.to != mark.from)
            return segment_distance_squared(p, mark.from, mark.to) <= (tolerance + 4.0f) * (tolerance + 4.0f);
        return false;
    }
    return true;
}

std::vector<Point> sample_path(const std::vector<Point>& input, float step) {
    if (input.empty()) return {};
    std::vector<Point> samples{input.front()};
    for (size_t i = 1; i < input.size(); ++i) {
        const Point a = input[i - 1], b = input[i];
        const auto count = std::max(1, static_cast<int>(std::ceil(std::hypot(b.x - a.x, b.y - a.y) / step)));
        for (int j = 1; j <= count; ++j) {
            const double t = static_cast<double>(j) / count;
            auto p = Point{a.x + static_cast<int>(std::lround((b.x - a.x) * t)),
                           a.y + static_cast<int>(std::lround((b.y - a.y) * t))};
            if (p != samples.back()) samples.push_back(p);
        }
    }
    return samples;
}
} // namespace

Rect Mark::text_box() const {
    if (measured_text.x > 0 && measured_text.y > 0) {
        return {from.x, from.y, from.x + std::max(20, measured_text.x), from.y + std::max(20, measured_text.y)};
    }
    const int font = std::max(8, static_cast<int>(size));
    int lines = 1;
    size_t max_cols = 0;
    size_t cur_cols = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r') {
            if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            max_cols = std::max(max_cols, cur_cols);
            cur_cols = 0;
            ++lines;
        } else if (text[i] == L'\n') {
            max_cols = std::max(max_cols, cur_cols);
            cur_cols = 0;
            ++lines;
        } else {
            ++cur_cols;
        }
    }
    max_cols = std::max(max_cols, cur_cols);
    const int w = std::max(24, static_cast<int>(max_cols) * font + 16);
    const int h = std::max(font + 12, lines * (font + 6) + 8);
    return {from.x, from.y, from.x + w, from.y + h};
}

Rect Mark::bounds() const {
    if (tool == Tool::Text) {
        Rect box = text_box();
        if (callout_tail) {
            box = unite(box, Rect{callout_tail->x, callout_tail->y, callout_tail->x + 1, callout_tail->y + 1}.inflated(8));
        }
        return box;
    }
    if (tool == Tool::Number) {
        const int radius = std::max(10, static_cast<int>(size));
        Rect badge = Rect{from.x, from.y, from.x + 1, from.y + 1}.inflated(radius);
        if (to != from && std::hypot(to.x - from.x, to.y - from.y) > static_cast<double>(radius))
            badge = unite(badge, Rect{to.x, to.y, to.x + 1, to.y + 1}.inflated(2));
        return badge;
    }
    Rect result = between(from, to);
    result.right = std::max(result.left + 1, result.right);
    result.bottom = std::max(result.top + 1, result.bottom);
    if ((tool == Tool::Line || tool == Tool::Arrow) && !anchors.empty()) {
        for (const auto& pt : mark_curve_polyline(*this, 12)) {
            const int ix = static_cast<int>(std::lround(pt.x));
            const int iy = static_cast<int>(std::lround(pt.y));
            result = unite(result, {ix, iy, ix + 1, iy + 1});
        }
    }
    if (is_stroke(tool)) {
        for (const auto p : path) result = unite(result, {p.x, p.y, p.x + 1, p.y + 1});
        result = result.inflated(static_cast<int>(std::ceil(size)));
    }
    return result;
}

Mark Mark::moved(Point delta) const {
    auto result = *this;
    result.from = translated(from, delta);
    result.to = translated(to, delta);
    for (auto& p : result.path) p = translated(p, delta);
    for (auto& a : result.anchors) a = translated(a, delta);
    if (result.callout_tail) result.callout_tail = translated(*result.callout_tail, delta);
    return result;
}

bool Mark::has_shape() const {
    if (is_stroke(tool)) return !path.empty();
    if (tool == Tool::Number) return true;
    if (tool == Tool::Text) return !text.empty() || callout_tail.has_value();
    return from != to || !anchors.empty();
}

void Document::commit(Marks state) {
    history_.resize(cursor_ + 1);
    history_.push_back(std::move(state));
    if (history_.size() > 101) history_.erase(history_.begin());
    cursor_ = history_.size() - 1;
}

void Document::undo() { if (can_undo()) --cursor_; }
void Document::redo() { if (can_redo()) ++cursor_; }

void Document::push(Mark mark) {
    if (!mark.has_shape()) return;
    Marks state = marks();
    state.push_back(std::make_shared<Mark>(std::move(mark)));
    commit(std::move(state));
}

void Document::push_batch(std::vector<Mark> marks) {
    if (marks.empty()) return;
    Marks state = this->marks();
    state.reserve(state.size() + marks.size());
    for (auto& mark : marks) {
        if (mark.has_shape()) state.push_back(std::make_shared<Mark>(std::move(mark)));
    }
    if (state.size() > this->marks().size()) commit(std::move(state));
}

void Document::replace(size_t index, Mark mark) {
    if (index >= marks().size() || !mark.has_shape()) return;
    Marks state = marks();
    state[index] = std::make_shared<Mark>(std::move(mark));
    commit(std::move(state));
}

void Document::remove(size_t index) {
    if (index >= marks().size()) return;
    Marks state = marks();
    state.erase(state.begin() + static_cast<ptrdiff_t>(index));
    commit(std::move(state));
}

std::optional<size_t> Document::reorder(size_t index, bool forward, bool to_extreme) {
    const auto& current = marks();
    if (index >= current.size() || current.size() < 2) return std::nullopt;
    const size_t target = forward
        ? (to_extreme ? current.size() - 1 : std::min(current.size() - 1, index + 1))
        : (to_extreme ? 0 : (index > 0 ? index - 1 : 0));
    if (target == index) return std::nullopt;
    Marks state = current;
    auto item = std::move(state[index]);
    state.erase(state.begin() + static_cast<ptrdiff_t>(index));
    state.insert(state.begin() + static_cast<ptrdiff_t>(target), std::move(item));
    commit(std::move(state));
    return target;
}

void Document::clear() {
    if (!marks().empty()) commit({});
}

std::optional<size_t> Document::hit(Point p, int tolerance) const {
    const auto& state = marks();
    for (size_t i = state.size(); i > 0; --i)
        if (hits_mark(*state[i - 1], p, tolerance)) return i - 1;
    return std::nullopt;
}

int Document::next_number() const {
    int next = 1;
    for (const auto& mark : marks())
        if (mark->tool == Tool::Number) next = std::max(next, mark->number + 1);
    return next;
}

void Document::erase(const std::vector<Point>& sweep, float radius) {
    if (sweep.empty() || radius < 1) return;
    Marks result;
    bool changed = false;
    Rect eraser_area;
    for (auto p : sweep) eraser_area = unite(eraser_area, {p.x, p.y, p.x + 1, p.y + 1});
    eraser_area = eraser_area.inflated(static_cast<int>(std::ceil(radius)));
    const auto eraser_samples = sample_path(sweep, std::max(1.0f, radius / 2));
    for (const auto& item : marks()) {
        const auto& mark = *item;
        if (intersect(mark.bounds().inflated(static_cast<int>(std::ceil(mark.size))), eraser_area).empty()) {
            result.push_back(item);
            continue;
        }
        if (!is_stroke(mark.tool)) {
            const bool removed = std::any_of(eraser_samples.begin(), eraser_samples.end(), [&](Point p) {
                return hits_mark(mark, p, static_cast<int>(std::ceil(radius)));
            });
            if (!removed) result.push_back(item);
            changed |= removed;
            continue;
        }
        const auto samples = sample_path(mark.path, std::max(1.0f, radius / 3));
        const auto erased = [&](Point p) { return stroke_hit(sweep, p, radius + mark.size / 2); };
        if (std::none_of(samples.begin(), samples.end(), erased)) {
            result.push_back(item);
            continue;
        }
        changed = true;
        std::vector<Point> segment;
        const auto flush = [&] {
            if (segment.empty()) return;
            Mark part = mark;
            part.from = segment.front();
            part.to = segment.back();
            part.path = std::move(segment);
            segment.clear();
            result.push_back(std::make_shared<Mark>(std::move(part)));
        };
        for (const auto p : samples) {
            if (erased(p)) flush();
            else segment.push_back(p);
        }
        flush();
    }
    if (changed) commit(std::move(result));
}

} // namespace wsnip
