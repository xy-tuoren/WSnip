#include "core/scroll_panels.hpp"

#include <algorithm>

namespace wsnip::scroll_detail {
namespace {
constexpr int minimum_stroke_rows = 16;

// A thin antialiased stem can cover exactly half a short crop. At a
// zero vote the cancellation pass can end on an arbitrary glyph color.
// Accept only a unique mode flanked by the same background on both sides.
std::optional<uint32_t> stroke_background(const Image& image, Rect area, int x,
                                          std::span<const uint32_t> fill, std::span<const int> votes) {
    int left = x - 1, right = x + 1;
    if (left >= 0 && !votes[left]) --left;
    if (right < area.width() && !votes[right]) ++right;
    if (left < 0 || right >= area.width() || right - left > 3 ||
        votes[left] <= 0 || votes[right] <= 0 || fill[left] != fill[right]) return {};

    const auto paper = fill[left];
    int matching = 0;
    uint32_t ink = paper;
    bool mixed = false;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto pixel = image.row(y)[area.left + x];
        if (pixel == paper) ++matching;
        else if (ink == paper) ink = pixel;
        else if (ink != pixel) mixed = true;
    }
    if (!mixed || matching * 2 != area.height()) return {};
    return paper;
}
} // namespace

std::vector<uint32_t> panel_background(const Image& image, Rect area) {
    std::vector<uint32_t> colors(area.width());
    std::vector<int> votes(area.width());
    for (int y = area.top; y < area.bottom; ++y) {
        const auto row = image.row(y) + area.left;
        for (int x = 0; x < area.width(); ++x) {
            if (votes[x] == 0) { colors[x] = row[x]; votes[x] = 1; }
            else votes[x] += row[x] == colors[x] ? 1 : -1;
        }
    }
    if (area.height() >= minimum_stroke_rows && area.height() % 2 == 0) {
        for (int x = 0; x < area.width(); ++x) {
            if (votes[x]) continue;
            if (auto paper = stroke_background(image, area, x, colors, votes)) colors[x] = *paper;
        }
    }
    return colors;
}

bool visible_panel_background(const Image& image, Rect area, std::span<const uint32_t> fill) {
    // Staggered or wrapped labels can ink most scanlines, even though each
    // column has a clear background. Also require whole matching rows across
    // the selection so a synthetic combination of colors cannot pass.
    if (area.empty() || area.width() != static_cast<int>(fill.size())) return false;
    std::vector<int> votes(area.width(), area.height());
    int first = area.bottom, last = area.top, clear = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto row = image.row(y) + area.left;
        if (std::equal(fill.begin(), fill.end(), row)) {
            first = std::min(y, first); last = y; ++clear;
        } else {
            for (int x = 0; x < area.width(); ++x) votes[x] -= 2 * (row[x] != fill[x]);
        }
    }
    if (clear * 4 < area.height() || (last - first) * 2 < area.height()) return false;
    for (int x = 0; x < area.width(); ++x) {
        if (votes[x] > 0) continue;
        if (votes[x] < 0 || area.height() < minimum_stroke_rows ||
            stroke_background(image, area, x, fill, votes) != fill[x]) return false;
    }
    return true;
}

} // namespace wsnip::scroll_detail
