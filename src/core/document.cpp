#include "core/document.hpp"

#include <cmath>

namespace wsnip {
namespace {
Point translated(Point p, Point delta) { return {p.x + delta.x, p.y + delta.y}; }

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
    if (mark.tool == Tool::Line || mark.tool == Tool::Arrow)
        return segment_distance_squared(p, mark.from, mark.to) <= (mark.size + tolerance) * (mark.size + tolerance);
    if (mark.tool == Tool::Rectangle) {
        return std::min({std::abs(p.x - bounds.left), std::abs(p.x - bounds.right),
                         std::abs(p.y - bounds.top), std::abs(p.y - bounds.bottom)}) <= tolerance;
    }
    if (mark.tool == Tool::Ellipse && bounds.width() > tolerance && bounds.height() > tolerance) {
        const float rx = bounds.width() / 2.0f;
        const float ry = bounds.height() / 2.0f;
        const float dx = (p.x - bounds.left - rx) / rx;
        const float dy = (p.y - bounds.top - ry) / ry;
        return std::abs(std::sqrt(dx * dx + dy * dy) - 1.0f) * std::min(rx, ry) <= tolerance;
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

Rect Mark::bounds() const {
    if (tool == Tool::Text) {
        const int font = static_cast<int>(size);
        // An approximate hit box; layout itself is measured by DirectWrite.
        return {from.x, from.y, from.x + static_cast<int>(text.size()) * font + 12, from.y + font + 12};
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
    return result;
}

bool Mark::has_shape() const {
    if (is_stroke(tool)) return !path.empty();
    if (tool == Tool::Number) return true;
    if (tool == Tool::Text) return !text.empty();
    return from != to;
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
