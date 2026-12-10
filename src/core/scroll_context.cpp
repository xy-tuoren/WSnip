#include "core/scroll_context.hpp"
#include "core/scroll_panels.hpp"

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
// A fast first move can prove a fixed directory even if the two selections are
// disjoint. Require stationary pixels over the whole capture, visible edge text,
// a vertical separator and a background row actually present in the selection.
std::optional<int> fixed_directory(const Image& anchor, const Image& incoming, Rect selected, int known, bool right) {
    const int w = anchor.width();
    if (known < 0 || known > w * 2 / 5) return {};
    int still = known ? known : w * 2 / 5;
    const auto x_at = [w, right](int column) { return right ? w - 1 - column : column; };
    for (int y = 0; y < anchor.height() && still; ++y) {
        const auto a = anchor.row(y), b = incoming.row(y);
        int common = 0;
        while (common < still && a[x_at(common)] == b[x_at(common)]) ++common;
        still = common;
    }
    if (known) return still == known ? std::optional<int>{known} : std::nullopt;
    if (still < 4) return 0;
    int last_mark = -1, marked = 0;
    for (int c = 0; c < still; ++c) {
        const int x = x_at(c);
        const auto color = anchor.row(0)[x];
        for (int y = 1; y < anchor.height(); ++y) {
            if (anchor.row(y)[x] == color) continue;
            last_mark = c;
            ++marked;
            break;
        }
    }
    if (marked < 4) return 0;
    const int first = right ? w - still : last_mark + 1;
    const int last = right ? w - last_mark - 1 : still;
    const auto border = panel_separator(anchor, first, last, 0, anchor.height());
    if (!border) return 0;
    still = right ? w - *border : *border;
    const int x = right ? w - still : 0;
    const Rect area{x, selected.top, x + still, selected.bottom};
    if (!visible_panel_background(anchor, area, panel_background(anchor, area))) return {};
    return still;
}

} // namespace

// Index textured row transitions. Repeated fills, vertical rules and repeated scanlines
// within a glyph cannot vote for every occurrence of the same row in a long frame.
std::vector<uint64_t> context_landmarks(const Image& image, Rect body) {
    const int stride = std::max(1, (body.width() + 95) / 96);
    std::vector<uint64_t> keys(image.height());
    uint64_t previous = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto row = image.row(y);
        uint64_t key = 14695981039346656037ull;
        bool textured = false;
        for (int x = body.left; x < body.right; x += stride) {
            const auto value = row[x] & 0xffffffu;
            textured |= value != (row[body.left] & 0xffffffu);
            key = (key ^ value) * 1099511628211ull;
        }
        if (y && textured && key != previous) keys[y] = key;
        previous = key;
    }
    return keys;
}

namespace {
bool confirms(const Image& earlier, const Image& later, Rect selection, int distance, int top, int end,
              std::span<const uint64_t> later_keys) {
    const size_t bytes = static_cast<size_t>(selection.width()) * sizeof(uint32_t);
    const bool has_directory = selection.width() != earlier.width();
    const int quarter = std::max(1, selection.width() / 4);
    const size_t edge_bytes = static_cast<size_t>(quarter) * sizeof(uint32_t);
    std::array<int, 2> before{}, after{};
    for (int y = top; y < end; ++y) {
        const int local = y - distance;
        const auto row = later.row(local) + selection.left;
        if (std::memcmp(earlier.row(y) + selection.left, row, bytes)) return false;
        if (!later_keys[local]) continue;
        const auto unshifted = earlier.row(local) + selection.left;
        if (!std::memcmp(unshifted, row, bytes)) continue;
        // With stationary edges masked, a narrow video playing in the middle
        // could explain all the remaining motion. Check both sides of the body
        // at each end of the gap before accepting a displacement.
        const int right = selection.width() - quarter;
        const bool left_moves = !has_directory || std::memcmp(unshifted, row, edge_bytes) != 0;
        const bool right_moves = !has_directory || std::memcmp(unshifted + right, row + right, edge_bytes) != 0;
        if (y < selection.bottom) { before[0] += left_moves; before[1] += right_moves; }
        if (local >= selection.top) { after[0] += left_moves; after[1] += right_moves; }
    }
    return std::min({before[0], before[1], after[0], after[1]}) >= 2;
}

std::optional<int> context_displacement(const Image& anchor, const Image& incoming, Rect body) {
    const int h = anchor.height();
    const auto a = context_landmarks(anchor, body), b = context_landmarks(incoming, body);
    std::vector<int> votes(2 * h - 1);
    // At least one feature of the selected strip must identify the displacement.
    // Search in both directions so a selection near a window edge gets both views.
    for (int y = body.top; y < body.bottom; ++y) {
        if (!a[y] && !b[y]) continue;
        for (int other = 0; other < h; ++other) {
            if (b[y] && a[other] == b[y]) ++votes[h - 1 + other - y];
            if (a[y] && b[other] == a[y]) ++votes[h - 1 + y - other];
        }
    }
    const int min_jump = body.height() - std::max(20, body.height() * 12 / 100);
    std::optional<int> match;
    int candidates = 0;
    for (int dy = 1 - h; dy < h; ++dy) {
        if (votes[h - 1 + dy] < 4) continue;
        if (!dy) {
            const size_t bytes = static_cast<size_t>(body.height()) * anchor.width() * sizeof(uint32_t);
            if (!std::memcmp(anchor.row(body.top), incoming.row(body.top), bytes)) return {};
            continue;
        }
        const int distance = std::abs(dy);
        // Both selections must contribute ink to the verified overlap.
        const int top = std::max(body.top, distance), end = std::min(body.bottom + distance, h);
        if (top >= body.bottom || end <= body.top + distance) continue;
        const auto& earlier = dy > 0 ? a : b;
        const auto& later = dy > 0 ? b : a;
        // Blank lines between table rows can vote for hundreds of offsets. A
        // transition key uses this row and its predecessor, so skip the first
        // overlap row. A differing key rules out an exact pixel match.
        const int stride = std::max(1, (end - top) / 12);
        bool compatible = true;
        for (int y = top + 1; y < end; y += stride) {
            if (earlier[y] != later[y - distance]) { compatible = false; break; }
        }
        if (!compatible) continue;
        if (++candidates > 64) return {};
        if (!confirms(dy > 0 ? anchor : incoming, dy > 0 ? incoming : anchor, body, distance, top, end, later)) continue;
        if (distance < min_jump || match) return {};
        match = dy;
    }
    return match;
}
} // namespace

std::optional<ContextTravel> context_travel(const ContextSample& previous, const Image& incoming,
                                            PanelInsets known, bool learn_panels) {
    const Rect selected = previous.selection;
    const auto& anchor = previous.image;
    if (anchor.bounds() != incoming.bounds() || selected == anchor.bounds() || selected.height() < 48 ||
        selected.left != 0 || selected.right != anchor.width() || intersect(selected, anchor.bounds()) != selected) return {};
    PanelInsets panels;
    std::optional<int> dy;
    if (!known.left && !known.right) {
        // A printed row number or symbol can repeat at exactly the fling distance.
        // When every column follows the document, preserve those repeats.
        dy = context_displacement(anchor, incoming, selected);
        if (!dy && !learn_panels) return {};
    }
    if (!dy) {
        const auto left = (known.left || learn_panels) ? fixed_directory(anchor, incoming, selected, known.left, false) : std::optional<int>{0};
        const auto right = (known.right || learn_panels) ? fixed_directory(anchor, incoming, selected, known.right, true) : std::optional<int>{0};
        if (!left || !right) return {};
        panels = {*left, *right};
        if (!panels.left && !panels.right) return {};
        const Rect body{panels.left, selected.top, selected.right - panels.right, selected.bottom};
        if (body.width() * 2 <= selected.width()) return {};
        dy = context_displacement(anchor, incoming, body);
        if (!dy) return {};
    }
    const auto& earlier = *dy > 0 ? anchor : incoming;
    return ContextTravel{*dy, panels, earlier.crop({0, selected.bottom, selected.right, selected.top + std::abs(*dy)}), {}};
}
} // namespace scroll_detail
} // namespace wsnip
