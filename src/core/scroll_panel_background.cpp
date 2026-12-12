#include "core/scroll_panels.hpp"

#include <algorithm>
#include <cstdlib>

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

// A directory measured in a short selection can include the empty
// gutter beside the first paragraph. If later lines actually enter that
// gutter, expose their pixels already stored in the unmodified strips.
std::optional<PanelInsets> ScrollPanels::wider_article(const ContextView& prior, const ContextRows& current, int dy) const {
    const auto& previous = prior.image;
    const auto crop = prior.selection;
    const auto origin = prior.position;
    const int width = previous.width(), h = previous.height(), step = std::abs(dy);
    if (step < 4 || current.bounds() != previous.bounds() || step > crop.height() ||
        crop.height() < 48 || h <= crop.height() || crop.left || crop.right != width ||
        intersect(crop, current.bounds()) != crop) return {};
    const int top = std::min(crop.top, h / 4), bottom = std::max(crop.bottom, h - h / 4);
    if (bottom - top - step < 64) return {};
    auto proposed = insets(width, origin, origin + crop.height());
    bool revised = false;
    const auto& upper = dy > 0 ? previous : current;
    const auto& lower = dy > 0 ? current : previous;
    for (int side : {0, 1}) {
        const auto& panel = panels_[side];
        if (!panel.anchor || panel.first > origin || panel.end < origin + crop.height() || panel.footer ||
            panel.document_top || panel.keep_card_at_end) continue;
        const auto& old = *panel.anchor;
        const int size = old.pixels.width();
        if (size < 20 || size > width / 2 || old.x != (side ? width - size : 0) ||
            old.pixels.height() != crop.height() || static_cast<int>(old.fill.size()) != size ||
            (panel.head_pixels && panel.head_pixels->bounds() != old.pixels.bounds())) continue;
        const int inside = side ? old.x : old.x + size - 1;
        const int sign = side ? 1 : -1;
        const auto paper = old.fill[side ? 0 : size - 1];
        const auto moved = [&](int x) {
            int up = 0, down = 0, ink = 0;
            for (int y = top + step; y < bottom; ++y) {
                const auto value = upper.row(y)[x];
                if (value != lower.row(y - step)[x]) return -1;
                ink += value != paper;
                up += value != lower.row(y)[x];
                down += value != upper.row(y - step)[x];
            }
            if (!ink && !up && !down) return 0;
            const int evidence = std::min({up, down, ink});
            return evidence >= 4 ? evidence : -1;
        };
        if (moved(inside) < 4 || moved(inside - sign) < 4) continue;
        int reveal = 0, clear = 0;
        for (int i = 0; i < std::min(width / 16, size - 16); ++i) {
            const int x = inside + sign * i;
            const int local = x - old.x;
            if (old.fill[local] != paper) break;
            int y = 0;
            while (y < old.pixels.height() && old.pixels.row(y)[local] == paper &&
                   (!panel.head_pixels || panel.head_pixels->row(y)[local] == paper)) ++y;
            if (y < old.pixels.height()) break;
            const auto marks = moved(x);
            if (marks < 0) break;
            if (marks) { reveal = i + 1; clear = 0; }
            else if (++clear >= 4) break;
        }
        if (!reveal || clear < 4) continue;
        (side ? proposed.right : proposed.left) = size - reveal;
        revised = true;
    }
    return revised ? std::optional{proposed} : std::nullopt;
}

// Commit a smaller anchor only once the step passed all alignment and
// output limit checks. The old immutable anchor remains available to undo.
void ScrollPanels::reveal_article(const ContextView& prior, const ContextRows& current, int dy) {
    const auto revised = wider_article(prior, current, dy);
    if (!revised) return;
    for (int side : {0, 1}) {
        auto& panel = panels_[side];
        const int columns = side ? revised->right : revised->left;
        if (!panel.anchor || !columns) continue;
        const auto& old = *panel.anchor;
        const int size = old.pixels.width(), reveal = size - columns;
        if (reveal <= 0) continue;
        const int start = side ? reveal : 0, stop = start + columns;
        const auto slice = [start, stop](const Image& image) { return image.crop({start, 0, stop, image.height()}); };
        auto anchor = std::make_shared<const Anchor>(Anchor{old.x + start, old.top, slice(old.pixels),
            {old.fill.begin() + start, old.fill.begin() + stop}, old.card_top, old.confirmed_header, old.paint_height});
        if (panel.head_pixels) {
            if (panel.head_pixels.get() == &old.pixels) panel.head_pixels = {anchor, &anchor->pixels};
            else panel.head_pixels = std::make_shared<const Image>(slice(*panel.head_pixels));
        }
        panel.anchor = std::move(anchor);
    }
}

} // namespace wsnip::scroll_detail
