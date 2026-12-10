#include "core/scroll_context.hpp"

#include <cstdlib>
#include <cstring>

namespace wsnip {
Rect scroll_context_capture(Rect selection, Rect bounds, int dpi) {
    if (dpi < 48 || dpi > 768 || selection.width() < 32 || selection.height() < 48 ||
        selection.height() * 96ll >= 400ll * dpi || intersect(selection, bounds) != selection) return selection;
    const int regular = std::max(400 * dpi / 96, static_cast<int>(bounds.height() * 4ll / 5));
    const int target = std::min({1000 * dpi / 96, regular + selection.height() / 2,
                                 8 * 1024 * 1024 / selection.width(), bounds.height()});
    const int extra = target - selection.height();
    if (extra < std::max(1, 8 * dpi / 96)) return selection;
    const int top = std::clamp(selection.top - extra / 2, bounds.top, bounds.bottom - target);
    return {selection.left, top, selection.right, top + target};
}

namespace scroll_detail {
namespace {
// Index textured row transitions. Repeated fills, vertical rules and repeated scanlines
// within a glyph cannot vote for every occurrence of the same row in a long frame.
std::vector<uint64_t> landmarks(const Image& image) {
    const int stride = std::max(1, (image.width() + 95) / 96);
    std::vector<uint64_t> keys(image.height());
    uint64_t previous = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto row = image.row(y);
        uint64_t key = 14695981039346656037ull;
        bool textured = false;
        for (int x = 0; x < image.width(); x += stride) {
            const auto value = row[x] & 0xffffffu;
            textured |= value != (row[0] & 0xffffffu);
            key = (key ^ value) * 1099511628211ull;
        }
        if (y && textured && key != previous) keys[y] = key;
        previous = key;
    }
    return keys;
}

bool confirms(const Image& earlier, const Image& later, Rect selection, int distance,
              std::span<const uint64_t> later_keys) {
    // Both ends of a gap must be visible in both captures. A moving pane outside
    // the selection cannot supply missing rows on the strength of its own motion.
    const int top = std::max(selection.top, distance);
    const int end = std::min(selection.bottom + distance, earlier.height());
    if (top >= selection.bottom || end <= selection.top + distance) return false;
    const size_t bytes = static_cast<size_t>(earlier.width()) * sizeof(uint32_t);
    int before = 0, after = 0;
    for (int y = top; y < end; ++y) {
        const int local = y - distance;
        const auto row = later.row(local);
        if (std::memcmp(earlier.row(y), row, bytes)) return false;
        if (!later_keys[local] || !std::memcmp(earlier.row(local), row, bytes)) continue;
        if (y < selection.bottom) ++before;
        if (local >= selection.top) ++after;
    }
    return before >= 2 && after >= 2;
}
} // namespace

std::optional<ContextTravel> context_travel(const ContextSample& previous, const Image& incoming) {
    const Rect selected = previous.selection;
    const auto& anchor = previous.image;
    if (anchor.bounds() != incoming.bounds() || selected == anchor.bounds() || selected.height() < 48 ||
        selected.left != 0 || selected.right != anchor.width() || intersect(selected, anchor.bounds()) != selected) return {};
    const int h = anchor.height();
    const auto a = landmarks(anchor), b = landmarks(incoming);
    std::vector<int> votes(2 * h - 1);
    // At least one feature of the selected strip must identify the displacement.
    // Search in both directions so a selection near a window edge gets both views.
    for (int y = selected.top; y < selected.bottom; ++y) {
        if (!a[y] && !b[y]) continue;
        for (int other = 0; other < h; ++other) {
            if (b[y] && a[other] == b[y]) ++votes[h - 1 + other - y];
            if (a[y] && b[other] == a[y]) ++votes[h - 1 + y - other];
        }
    }
    const int min_jump = selected.height() - std::max(20, selected.height() * 12 / 100);
    std::optional<int> match;
    int candidates = 0;
    for (int dy = 1 - h; dy < h; ++dy) {
        if (votes[h - 1 + dy] < 4) continue;
        // Many recurring landmarks are a poor basis for borrowing outside pixels.
        if (++candidates > 64) return {};
        if (!dy) {
            const size_t bytes = static_cast<size_t>(selected.height()) * anchor.width() * sizeof(uint32_t);
            if (!std::memcmp(anchor.row(selected.top), incoming.row(selected.top), bytes)) return {};
            continue;
        }
        const int distance = std::abs(dy);
        if (!confirms(dy > 0 ? anchor : incoming, dy > 0 ? incoming : anchor, selected, distance, dy > 0 ? b : a)) continue;
        if (distance < min_jump || match) return {};
        match = dy;
    }
    if (!match) return {};
    const auto& earlier = *match > 0 ? anchor : incoming;
    return ContextTravel{*match, earlier.crop({0, selected.bottom, selected.right, selected.top + std::abs(*match)})};
}
} // namespace scroll_detail
} // namespace wsnip
