#include "core/scroll_context.hpp"
#include "core/scroll_panels.hpp"
#include "core/scroll_motion.hpp"

#include <cstdlib>
#include <cstring>

namespace wsnip {
namespace {
Rect alignment_band(Rect selection, Rect bounds, int dpi) {
    if (selection.height() * 96ll >= 400ll * dpi) return selection;
    const int above = std::max(0, selection.top - bounds.top);
    const int below = std::max(0, bounds.bottom - selection.bottom);
    const bool near_edge = std::min(above, below) < bounds.height() / 10;
    const int regular = std::max(400 * dpi / 96, static_cast<int>(bounds.height() * 4ll / 5));
    // A near-edge selection needs the opposite end of the window. Keep the existing
    // band around a centered selection, where extra toolbars can spoil the overlap.
    const int desired = near_edge ? above + selection.height() + below : regular + selection.height() / 2;
    const int target = std::min({1000 * dpi / 96, desired, 8 * 1024 * 1024 / selection.width()});
    const int extra = std::min(above + below, target - selection.height());
    if (extra < std::max(1, 8 * dpi / 96)) return selection;
    const int before = std::min(above, std::max(extra / 2, extra - below));
    return {selection.left, selection.top - before, selection.right, selection.bottom + extra - before};
}
} // namespace

Rect scroll_context_capture(Rect selection, Rect client, int dpi, ScrollAxis axis) {
    return scroll_capture_plan(selection, client, dpi, axis).alignment;
}

ScrollCapturePlan scroll_capture_plan(Rect selection, Rect client, int dpi, ScrollAxis axis) {
    const auto box = scroll_axes(selection, axis);
    const auto bounds = scroll_axes(client, axis);
    if (dpi < 48 || dpi > 768 || box.width() < 32 || box.height() < 48 || bounds.empty()) return {selection, selection};
    const int sx = std::min(16 * dpi / 96, box.width() / 10);
    const int sy = std::min(16 * dpi / 96, box.height() / 10);
    if (box.left < bounds.left - sx || box.right > bounds.right + sx ||
        box.top < bounds.top - sy || box.bottom > bounds.bottom + sy) return {selection, selection};
    const auto regular = scroll_axes(alignment_band(box, bounds, dpi), axis);
    const Rect full{box.left, std::min(box.top, bounds.top), box.right, std::max(box.bottom, bounds.bottom)};
    // Keep the same eight-megapixel ceiling used for the alignment band.
    if (full.height() > 8 * 1024 * 1024 / full.width()) return {regular, regular};
    return {scroll_axes(full, axis), regular};
}

namespace scroll_detail {
namespace {
// Contiguous screen-fixed columns from one edge. Never sample the opposite edge
// or include the scrolling article past the first changed pixel.
int stationary_width(const ContextRows& anchor, const ContextRows& incoming, int top, int end, int limit, bool right) {
    const int w = anchor.width();
    for (int y = top; y < end && limit; ++y) {
        const auto a = anchor.row(y), b = incoming.row(y);
        int common = 0;
        while (common < limit) {
            const int x = right ? w - 1 - common : common;
            if (a[x] != b[x]) break;
            ++common;
        }
        limit = common;
    }
    return limit;
}

// A stationary floating control can fill most of the crop, so its own
// color would win a vote for the background. The complete strip has already
// been compared in both frames. Require the same uninterrupted, solid margin
// for a whole crop outside the button and on both sides of it in the crop.
std::optional<uint32_t> exposed_background(const ContextRows& anchor, Rect area, int top, int end) {
    if (area.width() < 8 || area.width() > anchor.width() / 4 || end - top < area.height() * 2) return {};
    const auto color = anchor.row(area.top)[area.left];
    int clear = 0, run = 0, longest = 0;
    for (int y = top; y < end; ++y) {
        const auto* row = anchor.row(y);
        if (row[area.left] != color || row[area.right - 1] != color) return {};
        const bool blank = std::equal(row + area.left, row + area.right - 1, row + area.left + 1);
        if (blank) ++clear;
        if (blank && (y < area.top || y >= area.bottom)) longest = std::max(longest, ++run);
        else run = 0;
    }
    if (clear * 2 <= end - top || longest < area.height()) return {};
    return color;
}

} // namespace

// Navigation can share the article's background and have no vertical rule.
// Prefer the rule when visible. Otherwise keep only the proven stationary band.
std::optional<int> fixed_directory(const ContextRows& anchor, const ContextRows& incoming, Rect selected,
                                   int top, int end, int known, bool right, DirectoryProbe options) {
    const int w = anchor.width();
    if (known < 0 || known > w * 2 / 5) return {};
    int still = stationary_width(anchor, incoming, top, end, known ? known : w * 2 / 5, right);
    if (known) return still == known ? std::optional<int>{known} : std::nullopt;
    if (still < 4) return 0;
    int last_mark = -1, marked = 0;
    for (int c = 0; c < still; ++c) {
        const int x = right ? w - 1 - c : c;
        const auto color = anchor.row(top)[x];
        for (int y = top + 1; y < end; ++y) {
            if (anchor.row(y)[x] == color) continue;
            last_mark = c;
            ++marked;
            break;
        }
    }
    if (marked < 4) return 0;
    const int first = right ? w - still : last_mark + 1;
    const int last = right ? w - last_mark - 1 : still;
    if (const auto border = panel_separator(anchor.source, first, last, top + anchor.top, end + anchor.top)) still = right ? w - *border : *border;
    else if (options.trim_blank) still = last_mark + 1; // A wider article may later enter the empty gutter.
    const int x = right ? w - still : 0;
    const Rect area{x, selected.top + anchor.top, x + still, selected.bottom + anchor.top};
    if (auto* background = options.background) {
        *background = exposed_background(anchor, area.offset(0, -anchor.top), top, end);
        if (*background) return still;
    }
    if (!visible_panel_background(anchor.source, area, panel_background(anchor.source, area))) return {};
    return still;
}

// When a label is wider outside the crop, the gap between two selections
// can contain strokes the user never selected. Only extend a known side
// across columns that stayed fixed and are blank in both selected strips.
int stationary_label_extent(const ContextRows& a, const ContextRows& b, Rect body, int top, int bottom, int known, bool right) {
    if (known <= 0 || a.bounds() != b.bounds() || top < 0 || bottom > a.height() ||
        body.empty() || body.top < top || body.bottom > bottom) return known;
    const int still = stationary_width(a, b, top, bottom, a.width() * 2 / 5, right);
    int boundary = known, marked = 0;
    for (int i = known; i < still; ++i) {
        const int x = right ? a.width() - 1 - i : i;
        const auto background = a.row(body.top)[x];
        int y = body.top + 1;
        while (y < body.bottom && a.row(y)[x] == background) ++y;
        if (y < body.bottom) break;
        for (y = top; y < bottom; ++y) {
            if (a.row(y)[x] == background) continue;
            ++marked;
            boundary = i + 1;
            break;
        }
    }
    return marked >= 4 ? boundary : known;
}

// Index textured row transitions. Repeated fills, vertical rules and repeated scanlines
// within a glyph cannot vote for every occurrence of the same row in a long frame.
std::vector<uint64_t> context_landmarks(const ContextRows& image, Rect body) {
    // All rows in this band are hashed. The caller chooses which of them
    // vote, so different vertical search limits can use the same keys.
    auto* cache = image.height() <= ContextKeyCache::max_rows ? image.cache : nullptr;
    const Rect area{body.left, image.top, body.right, image.top + image.height()};
    if (cache) {
        for (const auto& entry : cache->entries)
            if (entry.area == area && !entry.rows.empty()) return entry.rows;
    }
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
    if (cache) {
        cache->entries[cache->next] = {area, keys};
        cache->next = (cache->next + 1) % cache->entries.size();
    }
    return keys;
}

namespace {
bool confirms(const ContextRows& earlier, const ContextRows& later, Rect selection, int distance, int top, int end,
              std::span<const uint64_t> later_keys, bool earlier_offscreen, bool later_offscreen, int context_ink) {
    const size_t bytes = static_cast<size_t>(selection.width()) * sizeof(uint32_t);
    const bool has_directory = selection.width() != earlier.width();
    const int quarter = std::max(1, selection.width() / 4);
    const size_t edge_bytes = static_cast<size_t>(quarter) * sizeof(uint32_t);
    std::array<int, 2> before{}, after{};
    int first_ink = 0, last_ink = 0, outside_ink = 0;
    for (int y = top; y < end; ++y) {
        const int local = y - distance;
        const auto row = later.row(local) + selection.left;
        if (std::memcmp(earlier.row(y) + selection.left, row, bytes)) return false;
        if (!later_keys[local]) continue;
        const auto unshifted = earlier.row(local) + selection.left;
        if (!std::memcmp(unshifted, row, bytes)) continue;
        if (y >= selection.bottom || local < selection.top) ++outside_ink;
        // With stationary edges masked, a narrow video playing in the middle
        // could explain all the remaining motion. Check both sides of the body
        // as well as the ink in each of the two selections.
        const int right = selection.width() - quarter;
        const bool left_moves = !has_directory || std::memcmp(unshifted, row, edge_bytes) != 0;
        const bool right_moves = !has_directory || std::memcmp(unshifted + right, row + right, edge_bytes) != 0;
        // When one selection cannot appear in the other frame, require extra
        // motion in the context on the other side of the visible selection.
        const bool first_witness = earlier_offscreen ? local >= selection.bottom
                                                     : y >= selection.top && y < selection.bottom;
        const bool last_witness = later_offscreen ? y < selection.top
                                                  : local >= selection.top && local < selection.bottom;
        if (first_witness && (!later_offscreen || std::memcmp(later.row(y) + selection.left, row, bytes))) {
            ++first_ink; before[0] += left_moves; before[1] += right_moves;
        }
        if (last_witness) { ++last_ink; after[0] += left_moves; after[1] += right_moves; }
    }
    // Require motion in each part and across the article, outside the footprint of a narrow animation.
    return outside_ink >= context_ink && first_ink >= (earlier_offscreen ? 6 : 2) && last_ink >= (later_offscreen ? 6 : 2) &&
           std::max(std::min(before[0], before[1]), std::min(after[0], after[1])) >= 2;
}

std::optional<int> context_displacement(const ContextRows& anchor, const ContextRows& incoming, Rect body, bool allow_edge_fling,
                                        std::optional<Rect> visible_body = {}) {
    const int h = anchor.height();
    auto moving = visible_body.value_or(anchor.bounds());
    // A fixed rail beyond a narrow crop can cover part of the overlap on a large jump.
    // Trim identical outer rows only. The gap and both selections must still have witnesses.
    if (!visible_body && allow_edge_fling) {
        const auto stationary = [&](int y) {
            return !std::memcmp(anchor.row(y), incoming.row(y), static_cast<size_t>(anchor.width()) * sizeof(uint32_t));
        };
        while (moving.top < body.top && stationary(moving.top)) ++moving.top;
        while (moving.bottom > body.bottom && stationary(moving.bottom - 1)) --moving.bottom;
    }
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
    // A first move of half a selection can establish the directory before the
    // next fling. Full-width short moves still use the regular stitcher.
    const int min_jump = body.width() == anchor.width() ? body.height() - std::max(20, body.height() * 12 / 100)
                                                        : body.height() / 2;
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
        // Keep the original one-sided edge-fling check if a selection left the moving band.
        const bool shared = moving.top + distance < body.bottom && body.top + distance < moving.bottom;
        const Rect visible = shared || visible_body ? moving : anchor.bounds();
        int top = std::max(body.top, visible.top + distance), end = std::min(body.bottom + distance, visible.bottom);
        if (visible_body) {
            const int outside_above = std::max(0, body.top + distance - top);
            const int outside_below = std::max(0, end - body.bottom);
            if (outside_above + outside_below < 24) continue;
        }
        const bool earlier_offscreen = top >= body.bottom;
        const bool later_offscreen = end <= body.top + distance;
        if (earlier_offscreen || later_offscreen) {
            // Near a window edge, a fling can move one selection entirely out of view.
            // Check a continuous band from the other selection to the shared part of
            // the gap, independent of a header or footer across the window.
            if (!allow_edge_fling || (earlier_offscreen && later_offscreen)) continue;
            const int room = earlier_offscreen ? visible.bottom - (body.bottom + distance)
                                                : body.top - (visible.top + distance);
            // Sparse text can have too few transitions in the first 48 rows.
            const int context_rows = visible_body ? std::clamp(room, 48, 128) : 48;
            if (earlier_offscreen) end = body.bottom + distance + context_rows;
            else top = body.top - context_rows;
            if (top < visible.top + distance || end > visible.bottom) continue;
        }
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
        if (!confirms(dy > 0 ? anchor : incoming, dy > 0 ? incoming : anchor, body, distance, top, end, later,
                      earlier_offscreen, later_offscreen, visible_body ? 3 : 0)) continue;
        if ((!visible_body && distance < min_jump) || match) return {};
        match = dy;
    }
    return match;
}
// Printed labels can repeat at the exact scroll distance on the opposite
// margin of a real fixed directory. Keep those labels on every printed page.
bool edge_scrolls(const ContextRows& upper, const ContextRows& lower, Rect selected, int distance, int x, int width) {
    if (!width) return false;
    const int top = std::max(selected.top, distance);
    const int end = std::min(upper.height(), selected.bottom + distance);
    for (int y = top; y < end; ++y) {
        if (std::memcmp(upper.row(y) + x, lower.row(y - distance) + x, static_cast<size_t>(width) * sizeof(uint32_t)))
            return false;
    }
    return true;
}
} // namespace

Image context_gap(const ContextRows& anchor, const ContextRows& incoming, Rect body, int dy, int earlier_end) {
    const int distance = std::abs(dy);
    if (distance <= body.height()) return {};
    const auto& earlier = dy > 0 ? anchor : incoming;
    const auto& later = dy > 0 ? incoming : anchor;
    const int gap_end = body.top + distance;
    if (gap_end <= earlier_end) return earlier.crop({body.left, body.bottom, body.right, gap_end});
    // The earlier view may end at a fixed footer. The later view exposes the missing rows above its selection.
    if (earlier_end == body.bottom)
        return later.crop({body.left, body.bottom - distance, body.right, gap_end - distance});
    Image gap(body.width(), gap_end - body.bottom);
    for (int y = body.bottom; y < gap_end; ++y) {
        const auto* source = y < earlier_end ? earlier.row(y) : later.row(y - distance);
        std::copy_n(source + body.left, gap.width(), gap.row(y - body.bottom));
    }
    return gap;
}
namespace {

enum class ContextAgreement { Unclear, Agrees, Conflicts };

ContextAgreement check_context_overlap(const ContextRows& earlier, const ContextRows& later, Rect body, Rect visible,
                                       int distance, int max_rows = 64) {
    // Check the longer exposed side for motion, including beyond any repeated rows
    // immediately adjacent to the selection.
    const int shared_start = visible.top + distance;
    const int shared_end = visible.bottom;
    const int after = std::max(body.bottom, shared_start);
    const int before = std::min(body.top + distance, shared_end);
    const bool below = shared_end - after >= before - shared_start;
    const int rows = std::min(max_rows, below ? shared_end - after : before - shared_start);
    if (rows < 24) return ContextAgreement::Unclear;
    const int start = below ? after : before - rows;
    const auto bytes = static_cast<size_t>(body.width()) * sizeof(uint32_t);
    const auto textured = [width = body.width()](const uint32_t* row) {
        return std::any_of(row + 1, row + width, [row](uint32_t pixel) { return pixel != row[0]; });
    };
    int agrees = 0, conflicts = 0;
    bool exact = true;
    for (int y = start; y < start + rows; ++y) {
        const auto* a = earlier.row(y) + body.left;
        const auto* b = later.row(y - distance) + body.left;
        const bool same = std::memcmp(a, b, bytes) == 0;
        exact &= same;
        if (!std::memcmp(a, later.row(y) + body.left, bytes)) continue;
        if (y > start && !std::memcmp(a, earlier.row(y - 1) + body.left, bytes) &&
            !std::memcmp(b, later.row(y - distance - 1) + body.left, bytes)) continue;
        if (!textured(a) && (same || !textured(b))) continue;
        if (same) ++agrees;
        else ++conflicts;
    }
    if (exact && agrees >= 3) return ContextAgreement::Agrees;
    if (conflicts >= 3 && conflicts > agrees) return ContextAgreement::Conflicts;
    return ContextAgreement::Unclear;
}
} // namespace

bool context_rejects_step(const ContextView& previous, const ContextRows& incoming, int proposed,
                          const ContextSample* prior, bool recovering, PanelInsets insets) {
    auto selected = previous.selection;
    selected.left += insets.left;
    selected.right -= insets.right;
    if (selected.empty()) return true;
    const int distance = std::abs(proposed);
    const bool long_step = distance * 2 > selected.height();
    if (!long_step && !recovering) return false;
    // A region that never moved with the selection may be another pane. Only
    // use the surrounding body already witnessed moving with the selected rows.
    auto visible = intersect(previous.moving_rows, previous.edge_body);
    // Undo clears page-end evidence. Recheck the two retained, aligned captures
    // on demand if the next accepted short move has not redrawn that evidence.
    const auto& rows = previous.image;
    if (visible.empty() && prior && prior->selection == selected.offset(0, rows.top) &&
        prior->image.bounds() == rows.source.bounds())
        visible = moving_context_rows(prior->view(rows.bounds().offset(0, rows.top)), rows, previous.position - prior->position, {});
    const auto& anchor = previous.image;
    const auto& earlier = proposed > 0 ? anchor : incoming;
    const auto& later = proposed > 0 ? incoming : anchor;
    if (visible.left == selected.left && visible.right == selected.right && intersect(visible, selected) == selected)
        return check_context_overlap(earlier, later, selected, visible, distance) == ContextAgreement::Conflicts;

    // A repeated paragraph can mimic a short overlap anywhere in the window.
    // An unproven long jump or a recovery needs matching ink beyond the selected rows.
    if (std::max(selected.top, anchor.height() - selected.bottom) < 24) return false;
    const int witness_rows = std::clamp(selected.height(), 64, 256);
    return check_context_overlap(earlier, later, selected, anchor.bounds(), distance, witness_rows) != ContextAgreement::Agrees;
}

std::optional<ContextTravel> context_travel(const ContextView& previous, const ContextRows& incoming,
                                            PanelInsets known, bool first_move) {
    const Rect selected = previous.selection;
    const auto& anchor = previous.image;
    if (anchor.bounds() != incoming.bounds() || selected == anchor.bounds() || selected.height() < 48 ||
        selected.left != 0 || selected.right != anchor.width() || intersect(selected, anchor.bounds()) != selected) return {};
    PanelInsets panels;
    std::optional<int> dy;
    if (!known.left && !known.right) {
        // A printed row number or symbol can repeat at exactly the fling distance.
        // When every column follows the document, preserve those repeats.
        dy = context_displacement(anchor, incoming, selected, true);
        if (!dy && !first_move) return {};
    }
    if (!dy) {
        // Prefer whole-window evidence. A table of contents may change its
        // active link far away from the strip and the rows that fill the gap.
        // In that case locate it near the selection, then check every screen
        // row from which an exported pixel could be taken, in either direction.
        const int pad = selected.height() / 2;
        const Rect nearby{0, std::max(0, selected.top - pad), selected.right,
                          std::min(anchor.height(), selected.bottom + pad)};
        PanelInsets tried{};
        for (const Rect probe : {anchor.bounds(), nearby}) {
            const auto directory = [&](int width, bool right) -> std::optional<int> {
                if (!width && !first_move) return 0;
                return fixed_directory(anchor, incoming, selected, probe.top, probe.bottom, width, right);
            };
            const auto left = directory(known.left, false), right = directory(known.right, true);
            if (!left || !right || (tried.left == *left && tried.right == *right)) continue;
            tried = {*left, *right};
            const Rect body{*left, selected.top, selected.right - *right, selected.bottom};
            if (body.width() * 2 <= selected.width()) continue;
            const auto shift = context_displacement(anchor, incoming, body, false);
            if (!shift) continue;
            const int distance = std::abs(*shift);
            const int top = std::min(selected.top, selected.bottom - distance);
            const int end = std::max(selected.bottom, selected.top + distance);
            if ((top < probe.top || end > probe.bottom) &&
                (stationary_width(anchor, incoming, top, end, *left, false) != *left ||
                 stationary_width(anchor, incoming, top, end, *right, true) != *right)) continue;
            const ContextRows& upper = *shift > 0 ? anchor : incoming;
            const ContextRows& lower = *shift > 0 ? incoming : anchor;
            panels.left = !known.left && edge_scrolls(upper, lower, selected, distance, 0, *left) ? 0 : *left;
            panels.right = !known.right && edge_scrolls(upper, lower, selected, distance, body.right, *right) ? 0 : *right;
            if (!panels.left && !panels.right) continue;
            dy = shift;
            break;
        }
        if (!dy) return {};
    }
    return ContextTravel{*dy, panels, context_gap(anchor, incoming, selected, *dy, anchor.height()), {}};
}

// The selection can be temporarily blank beneath a fixed bar. If there
// are no strokes in it to track, require evidence near both ends of the
// shared body and exact pixels from the bar through the entire overlap.
std::optional<ContextTravel> verified_margin_travel(const ContextView& previous, const ContextRows& incoming,
                                                      const MotionEvidence& motion) {
    if (!motion.dy || !*motion.dy || (!motion.touches_selection && !motion.spans_overlap)) return {};
    const auto& anchor = previous.image;
    const auto crop = previous.selection;
    const auto layout = late_header_match(anchor, incoming, &motion);
    if (layout) {
        if (layout->overlap_top > crop.top) return {};
    } else if (!motion.touches_selection || !motion.spans_article || !motion.spans_overlap ||
               !repeated_margin_edges(anchor, incoming, crop, *motion.dy)) return {};
    return ContextTravel{*motion.dy, {}, context_gap(anchor, incoming, crop, *motion.dy, anchor.height()), {}};
}

// A highlighted chapter can cover most of a short crop. Both previously
// verified directories must still span the last selection. Look for their
// original background over the full window before filling a missed strip.
std::optional<ContextTravel> ScrollPanels::pinned_fling(const ContextView& previous, const ContextRows& incoming,
                                                         const MotionEvidence& motion) const {
    const auto& anchor = previous.image;
    const auto crop = previous.selection;
    if (!motion.dy || !motion.spans_article || *motion.dy <= 0 || crop.height() < 48) return {};
    for (const auto& side : panels_) {
        if (!side.anchor || side.first > previous.position || side.end < previous.position + crop.height()) return {};
    }
    const int verified = panels_[0].anchor->confirmed_header;
    const bool paired = verified && verified == panels_[1].anchor->confirmed_header && motion.touches_selection &&
                        crop.bottom - std::max(crop.top, verified) >= 48;
    if (!paired && *motion.dy < crop.height()) return {};
    const auto columns = insets(anchor.width(), previous.position, previous.position + crop.height());
    const auto layout = stopped_header_match(anchor, incoming, columns, *motion.dy, true);
    if (!layout) return {};
    const int top = layout->overlap_top, h = anchor.height();
    if (paired && top == verified) {
        // The two directories were measured before and after they stopped.
        // Reconfirm the same divider and all three article columns on every jump.
        const auto exact = [&] {
            const int right = anchor.width() - columns.right;
            for (int y = top; y < h - *motion.dy; ++y) {
                const auto* before = anchor.row(y + *motion.dy);
                if (!std::equal(before + columns.left, before + right, incoming.row(y) + columns.left)) return false;
            }
            return true;
        };
        if (motion.spans_overlap || exact()) {
            ContextTravel result{*motion.dy, columns, {}, Image(anchor.width(), *motion.dy)};
            append_below_header(result.extension, 0, anchor, incoming, crop, top, *motion.dy);
            return result;
        }
    }
    if (top > crop.top || *motion.dy < crop.height()) return {};
    if (!motion.spans_overlap && !motion.touches_selection) {
        if (*motion.dy < crop.bottom || crop.top + *motion.dy < h) return {};
        const auto body = [top](const ContextRows& image) {
            return ContextRows(image.source, {0, image.top + top, image.width(), image.top + image.height()});
        };
        const auto checked = measure_motion(body(anchor), body(incoming), crop.offset(0, -top));
        if (checked.dy != motion.dy || !checked.spans_overlap || !checked.spans_article) return {};
    }
    for (const auto& side : panels_) {
        const auto& stored = *side.anchor;
        const int count = std::min(static_cast<int>(stored.fill.size()), scrollbar_start(anchor.width()) - stored.x);
        if (count < 16) return {};
        int clear = 0, first = h, last = 0;
        for (int y = top; y < h; ++y) {
            const auto* row = anchor.row(y) + stored.x;
            if (!std::equal(row, row + count, stored.fill.data()) ||
                !std::equal(row, row + count, incoming.row(y) + stored.x)) continue;
            first = std::min(first, y);
            last = y;
            ++clear;
        }
        // A footer or a long example can fill the lower directory.
        // Require clear rows across half the panel or on both sides
        // of the entire crop, with enough samples in either case.
        const bool surrounds = first < crop.top && last >= crop.bottom;
        if (clear * 8 < h - top || (!surrounds && (last - first) * 2 < h - top)) return {};
    }
    return ContextTravel{*motion.dy, columns, context_gap(anchor, incoming, crop, *motion.dy, h), {}};
}

// The narrow crop may contain only a few strokes and a long stretch of
// whitespace. A window-wide candidate still has to match every shared
// pixel across the two selections and the gap. A wider field can also
// prove a centered fling where neither selection survives in the other view.
std::optional<ContextTravel> measured_travel(const ContextView& previous, const ContextRows& incoming,
                                             const MotionEvidence& motion, PanelInsets known, Margins fixed) {
    if (!motion.dy) return {};
    const auto& anchor = previous.image;
    const int dy = *motion.dy, distance = std::abs(dy), w = anchor.width(), h = anchor.height();
    auto body = previous.selection;
    body.top += fixed.top;
    body.bottom -= fixed.bottom;
    if (body.height() < 48 || h - body.height() < 48 || !distance || distance >= h) return {};
    int first = fixed.top ? body.top : 0, last = fixed.bottom ? body.bottom : h;
    const bool supported = motion.spans_overlap || motion.tracked_margin;
    const bool offscreen = !fixed.top && !fixed.bottom && motion.spans_article &&
        distance >= body.bottom && body.top + distance >= h;
    if (supported || offscreen) {
        if (!fixed.top && body.top - distance < h / 4)
            first = outer_bar(anchor, incoming, motion, known, body.top, false);
        if (!fixed.bottom && h - body.bottom - distance < h / 4)
            last -= outer_bar(anchor, incoming, motion, known, h - body.bottom, true);
    }
    int begin = std::max(first + distance, body.top);
    int end = std::min(last, body.bottom + distance);
    if (end - begin < 32) return {};
    const bool disjoint = begin >= body.bottom && end <= body.top + distance;
    // A few rows of a crop may still be visible on the opposite edge,
    // with no room for the usual second witness beyond that crop.
    const bool clipped = !disjoint && ((begin >= body.bottom && end + 48 > last) ||
                                       (end <= body.top + distance && begin - 48 < first + distance));
    if (clipped) {
        if (!motion.spans_article || !motion.spans_overlap) return {};
        begin = first + distance;
        end = last;
    }
    const bool short_join = disjoint && (!motion.spans_overlap || end - begin < std::max(64, (last - first) / 4));
    if (short_join) {
        // A fixed bar can consume the far end of the apparent overlap.
        // Recheck the same displacement independently in the moving band.
        if (!offscreen || (!first && last == h) || end - begin < std::max(96, body.height() / 2)) return {};
        const auto trimmed = [first, last, w](const ContextRows& image) {
            return ContextRows(image.source, {0, image.top + first, w, image.top + last});
        };
        const auto verify = measure_motion(trimmed(anchor), trimmed(incoming), body.offset(0, -first));
        if (verify.dy != motion.dy || !verify.spans_overlap || !verify.spans_article) return {};
    } else if (clipped) {
        if (end - begin < std::max(64, (last - first) / 4)) return {};
    } else if (!disjoint) {
        if (!motion.touches_selection && !supported) return {};
        // If one selection has left the overlap, the other alone does
        // not verify its surroundings. Include the adjacent context too.
        if (begin >= body.bottom) end += 48;
        if (end <= body.top + distance) begin -= 48;
        if (begin < first + distance || end > last) return {};
    }

    const auto& upper = dy > 0 ? anchor : incoming;
    const auto& lower = dy > 0 ? incoming : anchor;
    const auto matches = [&](int left, int right) {
        const auto bytes = static_cast<size_t>(right - left) * sizeof(uint32_t);
        for (int y = begin; y < end; ++y)
            if (std::memcmp(upper.row(y) + left, lower.row(y - distance) + left, bytes)) return false;
        return true;
    };
    PanelInsets panels;
    PanelColors background{};
    bool witnessed = !short_join && (disjoint || motion.touches_selection);
    Rect illustration{};
    bool use_previous_picture = false;
    if (known.left || known.right || !matches(0, w)) {
        // Only pixels between the horizontal bars can belong to a directory.
        // Check the whole strip, including the join. Only a previously
        // confirmed side can change its active link during this step.
        const int top = std::min(body.top, begin - distance), bottom = std::max(body.bottom, end);
        bool changed_link = false;
        const auto side = [&](int known_width, bool right_side) -> std::optional<int> {
            auto width = fixed_directory(anchor, incoming, body, top, bottom, known_width, right_side,
                                         {.background = &background[right_side ? 1 : 0]});
            if (width || !known_width || known_width > w * 2 / 5 || !motion.spans_overlap || !motion.spans_article)
                return width;
            const int x = right_side ? w - known_width : 0;
            if (!link_highlight_changed(anchor, incoming, {x, top, x + known_width, bottom})) return {};
            changed_link = true;
            return known_width;
        };
        const auto left = side(known.left, false), right = side(known.right, true);
        if (!left || !right || (*left + *right) * 2 >= w) return {};
        const bool exact = matches(*left, w - *right);
        if (!exact && (known.left || known.right) && !fixed.top && !fixed.bottom &&
            (motion.spans_overlap || short_join) && motion.spans_article) {
            const int x0 = known.left ? stationary_label_extent(anchor, incoming, body, top, bottom, known.left, false) : *left;
            const int x1 = w - (known.right ? stationary_label_extent(anchor, incoming, body, top, bottom, known.right, true) : *right);
            if ((x0 > *left || x1 < w - *right) && (x1 - x0) * 2 > w && matches(x0, x1) &&
                distinct_moving_rows(upper, lower, {x0, begin, x1, end}, distance)) {
                auto gap = context_gap(anchor, incoming, body, dy, last);
                const auto* fill = anchor.row(body.top);
                for (int y = 0; y < gap.height(); ++y) {
                    std::copy(fill + *left, fill + x0, gap.row(y) + *left);
                    std::copy(fill + x1, fill + w - *right, gap.row(y) + x1);
                }
                ContextTravel travel{dy, {*left, *right}, std::move(gap), {}};
                travel.background = background;
                return travel;
            }
        }
        if (!exact) {
            if (changed_link || short_join || clipped || !motion.spans_overlap || !motion.spans_article) return {};
            const auto patch = moving_illustration(upper, lower, {*left, begin, w - *right, end}, distance);
            if (patch.empty()) return {};
            const bool inner = dy > 0 ? patch.top > begin : patch.bottom < end;
            const bool outer = dy > 0 ? patch.bottom < end : patch.top > begin;
            if (inner || outer) {
                illustration = patch.offset(0, -previous.selection.top - std::max(0, dy));
                use_previous_picture = !inner;
            }
        }
        // A line of text can look like a header when the first step is small.
        // A bar which repainted (e.g. a translucent toolbar) still needs a
        // visible divider in both views. Its edge must not move with the text.
        const auto bar = [&](int edge, int adjacent, int shifted, const ContextRows& outside,
                             const ContextRows& inside) {
            const auto* a = anchor.row(edge);
            const auto* b = incoming.row(edge);
            const int right_edge = w - *right;
            if (std::equal(a + *left, a + right_edge, b + *left)) return true;
            const auto* row = outside.row(edge);
            const auto* moved = inside.row(shifted);
            const auto* before = anchor.row(adjacent);
            const auto* after = incoming.row(adjacent);
            int divider = 0;
            for (int x = *left; x < right_edge; ++x)
                divider += a[x] != before[x] && b[x] != after[x] && row[x] != moved[x];
            return divider * 2 > right_edge - *left;
        };
        if (fixed.top && !bar(body.top - 1, body.top, body.top - 1 + distance, lower, upper)) return {};
        if (fixed.bottom && !bar(body.bottom, body.bottom - 1, body.bottom - distance, upper, lower)) return {};
        // Ink in a narrow video between otherwise still panels is insufficient.
        const int quarter = (w - *left - *right) / 4;
        for (int x : {*left, w - *right - quarter}) {
            int changes = 0;
            for (int y = begin; y < end && changes < 4; ++y)
                changes += std::memcmp(upper.row(y) + x, lower.row(y) + x, static_cast<size_t>(quarter) * sizeof(uint32_t)) != 0;
            if (changes < 4) witnessed = false;
        }
        if (changed_link) witnessed = false;
        if (!exact) witnessed = true; // Independent moving rows were confirmed beside the illustration.
        panels = {*left, *right};
    }
    if (!witnessed && (!(supported || short_join) ||
        !distinct_moving_rows(upper, lower, {panels.left, begin, w - panels.right, end}, distance))) return {};
    ContextTravel result{dy, panels, context_gap(anchor, incoming, body, dy, last), {}};
    result.background = background;
    result.illustration = illustration;
    result.use_previous_picture = use_previous_picture;
    return result;
}

std::optional<ContextBarTravel> context_bar_travel(const ContextView& previous, const ContextRows& incoming, Margins fixed,
                                                   bool detect_fixed, std::optional<int> proposed, bool& conflicting) {
    if (!fixed.top && !fixed.bottom) return {};
    const auto& anchor = previous.image;
    const auto selected = previous.selection;
    const auto same_rows = [&](int top, int rows) {
        return !rows || !std::memcmp(anchor.row(top), incoming.row(top),
            static_cast<size_t>(rows) * anchor.width() * sizeof(uint32_t));
    };
    // The bar detector can stop at the last text row within a toolbar. Its
    // trailing padding can share the body background, so check those rows too.
    if (detect_fixed) {
        constexpr int padding = 8;
        const int last_top = std::min(fixed.top + padding, selected.height() - fixed.bottom - 48);
        const int last_bottom = std::min(fixed.bottom + padding, selected.height() - fixed.top - 48);
        while (fixed.top && fixed.top < last_top && same_rows(selected.top + fixed.top, 1)) ++fixed.top;
        while (fixed.bottom && fixed.bottom < last_bottom && same_rows(selected.bottom - fixed.bottom - 1, 1)) ++fixed.bottom;
    }
    const Rect body{selected.left, selected.top + fixed.top, selected.right, selected.bottom - fixed.bottom};
    if (body.height() < 48 || !same_rows(selected.top, fixed.top) || !same_rows(body.bottom, fixed.bottom)) return {};
    const Rect visible{body.left, fixed.top ? body.top : 0, body.right, fixed.bottom ? body.bottom : anchor.height()};
    if (visible.height() - body.height() < 24) return {};
    if (proposed) {
        const int distance = std::abs(*proposed);
        const auto agreement = check_context_overlap(*proposed > 0 ? anchor : incoming, *proposed > 0 ? incoming : anchor,
                                                     body, visible, distance);
        if (agreement == ContextAgreement::Agrees) return {};
        // A short surviving overlap is vulnerable to repetition. For longer overlaps,
        // changes outside the selection only take precedence if another shift is verified.
        conflicting = agreement == ContextAgreement::Conflicts && distance * 2 >= body.height();
    }
    // A repeated row can supply a shorter false match inside the selection.
    // Use the unique movement verified in the wider body before committing.
    const auto dy = context_displacement(anchor, incoming, body, true, visible);
    if (!dy) return {};
    return ContextBarTravel{fixed, {*dy, {}, context_gap(anchor, incoming, body, *dy, visible.bottom), {}}};
}

Rect moving_context_rows(const ContextView& previous, const ContextRows& incoming, int dy, PanelInsets excluded,
                         Rect exact_band) {
    const auto& earlier = previous.image;
    const auto selected = previous.selection;
    const int left = excluded.left, right = selected.right - excluded.right;
    const int height = incoming.height();
    if (!dy || right - left <= selected.width() / 2 || std::abs(dy) >= height) return {};
    const auto bytes = static_cast<size_t>(right - left) * sizeof(uint32_t);
    const auto same = [&](const uint32_t* a, const uint32_t* b) { return std::memcmp(a + left, b + left, bytes) == 0; };
    const auto textured = [&](const uint32_t* row) {
        return std::memcmp(row + left, row + left + 1, bytes - sizeof(uint32_t)) != 0;
    };
    // Only the regular alignment band was compared in full. Supplementary
    // rows at the actual window edges still need an independent comparison.
    const auto verified = [&](int a, int b) {
        return a >= exact_band.top && b >= exact_band.top && a < exact_band.bottom && b < exact_band.bottom;
    };
    // Check both halves of the overlap. A row newly exposed in one frame
    // can still be witnessed at the same screen position in the other.
    enum class Row { Stop, Blank, Moving };
    const auto classify = [&](int y) {
        const auto* old = earlier.row(y);
        const auto* now = incoming.row(y);
        const bool ink = textured(now);
        if (ink && same(old, now)) return Row::Stop;
        const int before = y + dy, after = y - dy;
        if (before >= 0 && before < height && (verified(y, before) || same(now, earlier.row(before))))
            return ink ? Row::Moving : Row::Blank;
        if (after >= 0 && after < height && (verified(y, after) || same(old, incoming.row(after))))
            return textured(old) ? Row::Moving : Row::Blank;
        return Row::Stop;
    };
    Rect rows = selected;
    for (int y = selected.top - 1; y >= 0; --y) {
        const auto evidence = classify(y);
        if (evidence == Row::Stop) break;
        if (evidence == Row::Moving) rows.top = y;
    }
    for (int y = selected.bottom; y < height; ++y) {
        const auto evidence = classify(y);
        if (evidence == Row::Stop) break;
        if (evidence == Row::Moving) rows.bottom = y + 1;
    }
    return rows;
}
bool context_body_changed(const Image& previous, const Image& incoming, Rect body) {
    const int row_threshold = std::max(48, body.height() / 8);
    if (body.empty() || body.height() < row_threshold) return false;
    constexpr int samples = 16;
    int changed_rows = 0;
    for (int y = body.top; y < body.bottom; ++y) {
        const auto a = previous.row(y), b = incoming.row(y);
        int changes = 0;
        for (int i = 0; i < samples; ++i) {
            const int x = body.left + (2 * i + 1) * body.width() / (2 * samples);
            changes += (a[x] & 0xffffffu) != (b[x] & 0xffffffu);
        }
        // A scroll-bar thumb or caret can change many rows but few columns.
        if (changes >= samples / 4 && ++changed_rows >= row_threshold) return true;
    }
    return false;
}

} // namespace scroll_detail
} // namespace wsnip
