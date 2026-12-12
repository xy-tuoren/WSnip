#include "core/scroll_overlays.hpp"

#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
int color_distance(uint32_t a, uint32_t b) {
    int distance = 0;
    for (int shift = 0; shift < 24; shift += 8)
        distance += std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
    return distance;
}

bool has_edge(const Image& image, int x, int y) {
    const auto pixel = image.row(y)[x];
    return (x >= 2 && color_distance(pixel, image.row(y)[x - 2]) > 60) ||
           (x + 2 < image.width() && color_distance(pixel, image.row(y)[x + 2]) > 60) ||
           (y >= 2 && color_distance(pixel, image.row(y - 2)[x]) > 60) ||
           (y + 2 < image.height() && color_distance(pixel, image.row(y + 2)[x]) > 60);
}
} // namespace

std::vector<Rect> stationary_overlays(const Frame& previous, const Frame& current, int dy, Rect body,
                                      std::span<const Rect> known_overlays) {
    auto area = body;
    const int sample_width = scrollbar_start(current.image.width());
    area.right = std::min(area.right, sample_width);
    area.top = std::max(area.top, current.image.height() / 5);
    if (!dy || area.width() < 48 || area.height() < 32) return {};

    // Scan pixels only in bands that disagree after compensating for the scroll.
    // A stationary edge must stay in place and fail to follow the document.
    const int cell = std::clamp(current.image.width() / 128, 4, 8);
    const int columns = (area.width() + cell - 1) / cell;
    const int rows = (area.height() + cell - 1) / cell;
    std::vector<uint8_t> seeds;
    const auto covered = [known_overlays](Point p) {
        return std::any_of(known_overlays.begin(), known_overlays.end(), [p](Rect mask) { return mask.contains(p); });
    };
    for (int y = area.top; y < area.bottom; y += 2) {
        const bool compare_previous = y + dy >= body.top && y + dy < body.bottom;
        const bool compare_current = y - dy >= body.top && y - dy < body.bottom;
        if (!compare_previous && !compare_current) continue;
        const auto* old = previous.image.row(y);
        const auto* now = current.image.row(y);
        const auto* previous_shifted = compare_previous ? previous.image.row(y + dy) : nullptr;
        const auto* current_shifted = compare_current ? current.image.row(y - dy) : nullptr;
        for (int lane = 0; lane < bands; ++lane) {
            if (compare_previous && current.rows[y][lane].hash == previous.rows[y + dy][lane].hash) continue;
            if (compare_current && previous.rows[y][lane].hash == current.rows[y - dy][lane].hash) continue;
            const int left = std::max(area.left, lane * sample_width / bands);
            const int right = std::min(area.right, (lane + 1) * sample_width / bands);
            for (int x = left + (left & 1); x < right; x += 2) {
                const auto color = now[x];
                if (color != old[x] && color_distance(color, old[x]) > 12) continue;
                if (previous_shifted && color_distance(color, previous_shifted[x]) <= 36) continue;
                if (current_shifted && color_distance(color, current_shifted[x]) <= 36) continue;
                if (!has_edge(current.image, x, y) || !has_edge(previous.image, x, y)) continue;
                // Repeated text can stay at the same screen position by chance. Require
                // a shifted comparison against an area that an existing overlay did not cover.
                if (!known_overlays.empty() && (!previous_shifted || covered({x, y + dy})) &&
                    (!current_shifted || covered({x, y - dy}))) continue;
                if (seeds.empty()) seeds.resize(static_cast<size_t>(rows) * columns);
                auto& value = seeds[(y - area.top) / cell * columns + (x - area.left) / cell];
                if (value < 2) ++value;
            }
        }
    }
    if (seeds.empty()) return {};

    // Join nearby evidence from the outline and icon. Leave wide bars and tall
    // columns to their own detectors, and pad for antialiased corners and shadow.
    std::vector<Rect> result;
    std::vector<int> stack;
    for (int seed = 0; seed < static_cast<int>(seeds.size()); ++seed) {
        if (seeds[seed] < 2) continue;
        seeds[seed] = 0;
        stack.push_back(seed);
        Rect cells{};
        int count = 0;
        while (!stack.empty()) {
            const int index = stack.back();
            stack.pop_back();
            const int x = index % columns, y = index / columns;
            cells = unite(cells, {x, y, x + 1, y + 1});
            ++count;
            for (int r = std::max(0, y - 2); r < std::min(rows, y + 3); ++r) {
                for (int c = std::max(0, x - 2); c < std::min(columns, x + 3); ++c) {
                    const int neighbor = r * columns + c;
                    if (seeds[neighbor] < 2) continue;
                    seeds[neighbor] = 0;
                    stack.push_back(neighbor);
                }
            }
        }
        const int width = cells.width() * cell, height = cells.height() * cell;
        if (count < 6 || width < 16 || height < 16 || width > area.width() / 2 || height > body.height() / 3) continue;
        Rect region{area.left + cells.left * cell, area.top + cells.top * cell,
                    area.left + cells.right * cell, area.top + cells.bottom * cell};
        region = intersect(region.inflated(cell), body);
        if (region.right >= area.right && area.right == sample_width) region.right = body.right;
        result.push_back(region);
        if (result.size() == 8) break;
    }
    return result;
}

bool overlay_still_in_place(const Image& previous, const Image& current, Rect area, bool scrolled) {
    const int stride = std::max(2, std::max(area.width(), area.height()) / 32);
    int edges = 0, retained = 0;
    for (int y = area.top; y < area.bottom; y += stride) {
        const auto* old = previous.row(y);
        const auto* now = current.row(y);
        for (int x = area.left; x < area.right; x += stride) {
            if (!has_edge(previous, x, y)) continue;
            ++edges;
            if (color_distance(old[x], now[x]) <= 12 && has_edge(current, x, y)) ++retained;
        }
    }
    // A scrolling backdrop can change the border around an otherwise unchanged button.
    return retained >= 8 && (scrolled ? retained * 5 >= edges * 2 : retained * 4 >= edges * 3);
}

void subtract_rect(std::vector<Rect>& remaining, Rect area, Rect cut) {
    const auto overlap = intersect(area, cut);
    if (overlap.empty()) { remaining.push_back(area); return; }
    for (const auto& piece : {Rect{area.left, area.top, area.right, overlap.top},
                              Rect{area.left, overlap.bottom, area.right, area.bottom},
                              Rect{area.left, overlap.top, overlap.left, overlap.bottom},
                              Rect{overlap.right, overlap.top, area.right, overlap.bottom}})
        if (!piece.empty()) remaining.push_back(piece);
}

} // namespace wsnip::scroll_detail
