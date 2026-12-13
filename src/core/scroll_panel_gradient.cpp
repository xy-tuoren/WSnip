#include "core/scroll_panels.hpp"

#include <algorithm>
#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
constexpr int repeat = ScrollPanels::Row::repeat;

bool same_line(const uint32_t* a, const uint32_t* b, int left, int right) {
    return std::equal(a + left, a + right, b + left);
}

// A dithered gradient can have a different shade in each of eight columns.
// Check all phases at both outer edges and in the gaps beside the article.
bool clear_margins(const uint32_t* row, int width, int left, int right, bool centered) {
    // Cropped articles can start directly on a stroke. Compare a full
    // period at the inside and outside of each stationary menu. The
    // leftmost period already supplies the reference colors.
    const int a = centered ? left - repeat : left;
    const int b = centered ? right : right - repeat;
    if (!centered && !same_line(row, row + repeat, 0, repeat)) return false;
    for (int first : {a, b, width - repeat})
        for (int x = first; x < first + repeat; ++x)
            if (row[x] != row[x % repeat]) return false;
    for (int x = 1; x < repeat; ++x) {
        if ((row[x] ^ row[0]) & 0xff000000u) return false;
        for (int shift : {0, 8, 16})
            if (std::abs(int((row[x] >> shift) & 255u) - int((row[0] >> shift) & 255u)) > 8) return false;
    }
    return true;
}

// A stationary opaque glyph does not change. On its translucent edges
// each channel can move only toward the new background by at most the
// change in that background. A new line of footer text fails this check.
bool stationary_ink(const uint32_t* paper, const uint32_t* ink, const uint32_t* b, int begin, int end, int& rows) {
    int strokes = 0;
    for (int x = begin; x < end; ++x) {
        const int phase = x % repeat;
        const uint32_t pixel = ink[x - begin];
        if (pixel == paper[phase] && b[x] == b[phase]) continue;
        if ((pixel ^ b[x]) & 0xff000000u) return false;
        const bool touches_paper = pixel == paper[phase] || b[x] == b[phase];
        int contrast = 0;
        for (int shift : {0, 8, 16}) {
            const auto channel = [shift](uint32_t c) { return static_cast<int>((c >> shift) & 255u); };
            const int change = channel(b[x]) - channel(pixel);
            const int background = channel(b[phase]) - channel(paper[phase]);
            if (change < std::min(0, background) || change > std::max(0, background)) return false;
            // A very faint antialiased edge can round to the background.
            // Stronger strokes appearing or vanishing are a content change.
            if (touches_paper && std::abs(change - background) > 3) return false;
            contrast = std::max(contrast, std::abs(channel(pixel) - channel(paper[phase])));
        }
        strokes += contrast > 32;
    }
    rows += strokes >= 4;
    return true;
}
} // namespace

// Undo restores article rows from several different viewports. Their
// screen-relative controls no longer line up. Retain only the two outer
// columns of the last verified view, never a second full frame per step.
Image ScrollPanels::background_sides(const Image& frame, int position, size_t budget) const {
    const auto left = panels_[0].backdrop, right = panels_[1].backdrop;
    const int h = frame.height(), w = frame.width();
    if (frame.empty() || left.empty() || right.empty() || left.left || right.right != w || left.right >= right.left ||
        left.bottom != position + h || right.bottom != position + h) return {};
    const int columns = left.width() + right.width();
    if (static_cast<size_t>(columns) * h > budget / sizeof(uint32_t)) return {};
    Image result(columns, h);
    if (result.empty()) return {};
    for (int y = 0; y < h; ++y) {
        std::copy_n(frame.row(y), left.width(), result.row(y));
        std::copy_n(frame.row(y) + right.left, right.width(), result.row(y) + left.width());
    }
    return result;
}

std::optional<ContextTravel> ScrollPanels::moving_background(const ContextRows& previous, const ContextRows& current,
                                                            int position, Margins fixed, std::optional<int> proposed,
                                                            const Image* restored_sides, Rect crop) const {
    const int w = current.width(), h = current.height();
    if (w < 192 || h < 160 || h > ContextKeyCache::max_rows || previous.bounds() != current.bounds() ||
        fixed.bottom || fixed.top > h / 3) return {};
    const bool centered = !crop.empty();
    if (centered && (fixed.top || restored_sides || crop.left || crop.right != w ||
        crop.height() < 64 || crop.top < h / 4 || crop.bottom > h - h / 4)) return {};
    const int visible = centered ? crop.height() : h;
    for (const auto& side : panels_) {
        if (!side.anchor || side.end != position + visible || side.footer || side.keep_card_at_end ||
            side.extra.step || (side.extra.fill && side.extra.area.bottom != side.end) ||
            (!side.backdrop.empty() && side.backdrop.bottom != side.end)) return {};
    }
    const auto& l = panels_[0];
    const auto& r = panels_[1];
    const int left = l.extra.fill ? l.extra.area.right : l.anchor->pixels.width();
    const int right = r.extra.fill ? r.extra.area.left : r.anchor->x;
    if (left < 2 * repeat || right > w - 2 * repeat || right - left < w / 3) return {};
    if (restored_sides && (restored_sides->width() != left + w - right || restored_sides->height() != h)) return {};
    int changed = 0;
    for (int y = fixed.top; y < h; ++y) {
        if (!same_line(previous.row(y), current.row(y), 0, repeat)) ++changed;
    }
    if (changed < 4 && l.backdrop.empty()) return {};

    // Some full-width headings were excluded by the original document
    // match. A continuation can only ignore rows identical on screen.
    int top = fixed.top;
    while (top < h / 4 && same_line(previous.row(top), current.row(top), 0, w)) ++top;
    // A small viewport can contain only a handful of distinct text lines.
    // Require a unique shift, followed by an exact full-overlap comparison.
    const int minimum = std::clamp((h - top) / 32, 8, 12);
    const auto step = column_displacement(previous, current, left, right, top, minimum, 0);
    if (!step || *step <= 0 || (proposed && *step != *proposed) || *step * 3 > (h - top) * 2 ||
        (centered && *step > h / 2)) return {};
    const int reach = std::max(visible, *step);
    int left_rows = 0, right_rows = 0;
    for (int y = top; y < h; ++y) {
        const auto* a = previous.row(y);
        const auto* b = current.row(y);
        if (((a[0] ^ b[0]) & 0xff000000u) || !clear_margins(a, w, left, right, centered) ||
            !clear_margins(b, w, left, right, centered)) return {};
        if (y + *step < h) {
            const auto* shifted = previous.row(y + *step);
            if (!same_line(shifted, b, 0, repeat) || !same_line(shifted, b, left, right)) return {};
        }
        // A control far above or below both crops never contributes to
        // the join. The article and background still have to match there.
        if (centered && (y < crop.top - reach || y >= crop.bottom + reach)) continue;
        const auto* ink = restored_sides ? restored_sides->row(y) : a;
        if (!stationary_ink(ink, ink, b, 0, left, left_rows) ||
            !stationary_ink(ink, ink + (restored_sides ? left : right), b, right, w, right_rows)) return {};
    }
    if (std::min(left_rows, right_rows) < 12) return {};
    ContextTravel travel{*step, {}, {}, {}};
    if (centered) travel.gap = context_gap(previous, current, crop, *step, h);
    travel.moving_background = true;
    return travel;
}

void ScrollPanels::extend_background(int old_end, int new_end) {
    for (auto& panel : panels_) {
        const auto& original = *panel.anchor;
        const int left = original.x, right = original.x + original.pixels.width();
        if (panel.backdrop.empty()) {
            const auto added = panel.extra.area;
            panel.backdrop = {added.empty() ? left : std::min(added.left, left), old_end,
                              std::max(added.right, right), old_end};
        }
        panel.backdrop.bottom = panel.end = new_end;
        if (panel.extra.fill) panel.extra.area.bottom = new_end;
    }
}
} // namespace wsnip::scroll_detail
