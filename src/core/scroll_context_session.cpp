#include "core/scroll_stitcher.hpp"

#include "core/scroll_gutters.hpp"
#include "core/scroll_motion.hpp"

#include <cstdlib>

namespace wsnip {
namespace {
// Desktop Duplication can update the narrow bands around the excluded
// selection border before it delivers the rest of the same scroll. Keep the
// prior reference only if the interior and the rest of the window are exact.
bool partial_border_update(const Image& prior, const Image& incoming, Rect selection) {
    constexpr int radius = 8;
    const int h = prior.height();
    if (selection.height() < 48 || !selection.top || selection.bottom == h) return false;
    const auto same = [&](int begin, int end) {
        if (begin == end) return true;
        const auto* row = prior.row(begin);
        return std::equal(row, row + static_cast<size_t>(end - begin) * prior.width(), incoming.row(begin));
    };
    const int first = std::max(0, selection.top - radius), last = std::min(h, selection.bottom + radius);
    return !same(first, selection.top) && !same(selection.bottom, last) &&
           same(selection.top + radius, selection.bottom - radius) && same(0, first) && same(last, h);
}

// Sparse text outside a blank crop can shift without changing many rows.
// A measured displacement requires landmarks in two central columns.
// Ignore a caret or a scrollbar confined to a single column.
bool outside_motion_possible(const Image& first, const Image& next, Rect band, Rect unchanged) {
    if (unchanged.top <= band.top && unchanged.bottom >= band.bottom) return false;
    constexpr int columns = scroll_detail::bands;
    int changed = -1;
    for (int y = band.top; y < band.bottom; ++y) {
        if (y >= unchanged.top && y < unchanged.bottom) continue;
        for (int i = columns / 4; i < columns * 3 / 4; ++i) {
            if (i == changed) continue;
            const int left = first.width() * i / columns;
            const int right = (first.width() * (i + 1) + columns - 1) / columns;
            if (std::equal(first.row(y) + left, first.row(y) + right, next.row(y) + left)) continue;
            if (changed >= 0) return true;
            changed = i;
        }
    }
    return false;
}

// A repaint can start at the far end of the article, outside the selected
// rows. Require changes on both sides there and unchanged full-width bars
// above and below. A caret, a single sidebar or a moving bar is insufficient.
bool repainted_margin(const Image& prior, const Image& live, Rect body, Rect unchanged) {
    constexpr int depth = 8;
    if (body.left || body.right != live.width() || !body.top || body.bottom == live.height() ||
        body.height() < depth || (unchanged.top <= body.top && unchanged.bottom >= body.bottom)) return false;
    const int first = unchanged.top > body.top ? body.top : body.bottom - depth;
    const int side = body.width() / 4;
    bool left = false, right = false;
    for (int y = first; y < first + depth; ++y) {
        const auto a = prior.row(y), b = live.row(y);
        left |= !std::equal(a, a + side, b);
        right |= !std::equal(a + body.right - side, a + body.right, b + body.right - side);
        if (left && right) break;
    }
    return left && right && std::equal(prior.row(0), prior.row(body.top), live.row(0)) &&
           std::equal(prior.row(body.bottom), prior.row(prior.height()), live.row(body.bottom));
}

// When exactly one side of a stationary crop changes, the desktop may
// be presenting the next view early or completing the last one late.
// Only the last verified displacement can distinguish those two cases.
// Neither changes the position or any pixel in the exported strips.
bool resolve_partial_context(const scroll_detail::ContextSample& before, scroll_detail::ContextSample& reference,
                             Image& live, Rect band, Rect unchanged) {
    const auto box = reference.selection, body = reference.edge_body;
    const int step = reference.position - before.position;
    if (!step || band.height() < box.height() * 3 || before.selection != box ||
        before.image.bounds() != live.bounds() || body.width() < box.width() / 3 ||
        intersect(body, live.bounds()) != body || intersect(body, box).height() != box.height() ||
        (unchanged.top > band.top) == (unchanged.bottom < band.bottom)) return false;
    // A step longer than the crop needs the surrounding rows to align
    // the next frame. Exclude stationary bars from that overlap. Both
    // readings can agree inside it when a new repaint starts beyond it.
    // Short steps still use the crop itself to correct delayed margins.
    const bool bars = std::abs(step) >= box.height() && body.height() >= box.height() * 3 &&
                      repainted_margin(reference.image, live, body, unchanged);
    const int first = bars ? std::max({band.top, body.top, body.top - step}) : std::max(band.top, -step);
    const int last = bars ? std::min({band.bottom, body.bottom, body.bottom - step})
                          : std::min(band.bottom, live.height() - step);
    if (first > box.top || last < box.bottom) return false;

    bool stored = true, incoming = true;
    int corrected = 0;
    for (int y = first; y < last; ++y) {
        const auto* shifted = before.image.row(y + step) + body.left;
        const auto* prior = reference.image.row(y) + body.left;
        const auto* current = live.row(y) + body.left;
        if (!std::equal(shifted, shifted + body.width(), current)) incoming = false;
        if (!std::equal(shifted, shifted + body.width(), prior)) {
            if (!std::equal(prior, prior + body.width(), before.image.row(y) + body.left)) return false;
            stored = false;
            ++corrected;
        }
        if (!stored && !incoming) return false;
    }
    if (stored && incoming && !bars) return false;
    if (stored) {
        // Only the rows still on screen can complete an edge.
        reference.moving_rows = intersect(reference.moving_rows, unchanged);
    } else {
        if (corrected < 8) return false;
        const scroll_detail::PanelInsets sides{body.left, live.width() - body.right};
        const auto rows = scroll_detail::moving_context_rows(before.view(), live, step, sides);
        if (intersect(rows, box) != box) return false;
        reference.image = std::move(live);
        reference.keys = {};
        reference.moving_rows = rows;
        reference.edge_body = {body.left, rows.top, body.right, rows.bottom};
    }
    reference.blank = {};
    return true;
}

// A lost frame never replaces the last confirmed capture. A new short
// step can restore edge coverage if its whole selected overlap agrees
// and both sides of the surrounding article confirm that same movement.
bool recovered_movement(const scroll_detail::ContextRows& before, const scroll_detail::ContextRows& after,
                        Rect crop, int dy) {
    const int distance = std::abs(dy);
    if (!distance || crop.height() - distance < 32 || before.bounds() != after.bounds() ||
        before.height() > scroll_detail::ContextKeyCache::max_rows || before.width() < 96) return false;
    const auto& upper = dy > 0 ? before : after;
    const auto& lower = dy > 0 ? after : before;
    const auto count = static_cast<size_t>(crop.height() - distance) * before.width();
    const auto* start = upper.row(crop.top + distance);
    return std::equal(start, start + count, lower.row(crop.top)) &&
           scroll_detail::moving_article_sides(before, after, 0, before.width(), 0, dy);
}

// The selected rows have stopped but a tile next to a fixed bar may
// still show an older position. Only accept the new margin if the two
// clean frames agree over their entire overlap and the old tile has
// exactly one match in the new article, in the direction of travel.
bool restore_margin_tile(const scroll_detail::ContextSample& before, scroll_detail::ContextSample& partial,
                         Image& live, Rect unchanged) {
    constexpr int limit = 192;
    const auto box = partial.selection, body = before.edge_body;
    const int step = partial.position - before.position;
    const int h = live.height(), w = live.width();
    if (!step || before.selection != box || before.image.bounds() != live.bounds() ||
        body.left || body.right != w || body.top < 8 || h - body.bottom < 8 ||
        body.height() < std::abs(step) + 64 || intersect(body, box) != box ||
        partial.gutters.left || partial.gutters.right) return false;
    const bool down = step > 0;
    const int depth = down ? body.bottom - unchanged.bottom : unchanged.top - body.top;
    if (depth <= 0 || depth > limit || (down ? unchanged.top > body.top : unchanged.bottom < body.bottom)) return false;
    const auto fixed = [&](int first, int last) {
        return std::equal(before.image.row(first), before.image.row(last), live.row(first)) &&
               std::equal(partial.image.row(first), partial.image.row(last), live.row(first));
    };
    if (!fixed(0, body.top) || !fixed(body.bottom, h)) return false;
    if (!recovered_movement({before.image, body}, {live, body}, {0, 0, w, body.height()}, step)) return false;

    Rect tile{w, down ? unchanged.bottom : body.top, 0, down ? body.bottom : unchanged.top};
    for (int y = tile.top; y < tile.bottom; ++y) {
        const auto old = partial.image.row(y), current = live.row(y);
        for (int x = 0; x < w; ++x) if (old[x] != current[x]) {
            tile.left = std::min(tile.left, x);
            tile.right = std::max(tile.right, x + 1);
        }
    }
    if (tile.empty()) return false;
    // A thin stroke by itself cannot prove a shift. Verify the full row.
    if (tile.width() < 8) { tile.left = 0; tile.right = w; }
    int matches = 0, budget = 8 * 1024 * 1024;
    for (int lag = 1; lag <= limit; ++lag) {
        const int dy = down ? -lag : lag;
        if (tile.top + dy < body.top || tile.bottom + dy > body.bottom) break;
        int y = tile.top;
        for (; y < tile.bottom; ++y) {
            if (tile.width() > budget) return false;
            budget -= tile.width();
            const auto old = partial.image.row(y);
            if (!std::equal(old + tile.left, old + tile.right, live.row(y + dy) + tile.left)) break;
        }
        if (y == tile.bottom && ++matches > 1) return false;
    }
    if (matches != 1) return false;
    const auto rows = scroll_detail::moving_context_rows(before.view(), live, step, {});
    if (intersect(rows, box) != box || (down ? rows.bottom : rows.top) != (down ? body.bottom : body.top)) return false;
    partial.image = std::move(live);
    partial.keys = {};
    partial.moving_rows = rows;
    partial.edge_body = body;
    partial.blank = {};
    return true;
}

// A thin band immediately next to a fixed bar can be one composition
// behind. The middle frame may only lose its vote there if all of those
// rows are found at one different, older position in the latest frame.
// Recompute coverage from the two clean views without changing motion.
bool recover_bar_margin(const scroll_detail::ContextSample& before, const scroll_detail::ContextSample& partial,
                        const Image& latest, int position, Rect& rows) {
    const int motion = partial.position - before.position, dy = position - partial.position;
    const int total = motion + dy;
    const auto box = partial.selection;
    const auto body = before.edge_body;
    const int h = latest.height(), w = latest.width();
    if (!motion || (dy && (motion > 0) != (dy > 0)) || std::abs(total) + 32 > box.height() ||
        rows.empty() || box != before.selection || before.image.bounds() != latest.bounds() ||
        (!partial.edge_body.empty() && (partial.edge_body.left || partial.edge_body.right != w)) ||
        body.left || body.right != w || intersect(body, box) != box ||
        intersect(body, latest.bounds()) != body) return false;
    const bool down = motion > 0;
    const int edge = down ? body.bottom : body.top;
    const int missing = down ? edge - rows.bottom : rows.top - edge;
    constexpr int rim = 16;
    if (missing <= 0 || missing > rim + std::abs(dy) ||
        (down ? h - edge : edge) < 8 || (down ? edge - box.bottom : box.top - edge) < rim + std::abs(total))
        return false;
    const auto same = [w](const Image& a, int y, const Image& b, int z) {
        return std::equal(a.row(y), a.row(y) + w, b.row(z));
    };
    const int sign = down ? -1 : 1, outer = down ? edge - 1 : edge;
    for (int i = 1; i <= 8; ++i) {
        const int y = outer - sign * i;
        if (!same(before.image, y, latest, y) || !same(partial.image, y, latest, y)) return false;
    }
    int depth = rim;
    while (depth > 0) {
        const int y = outer + sign * (depth - 1);
        if (!same(partial.image, y, latest, y - dy)) break;
        --depth;
    }
    if (!depth) return false;
    int matches = 0;
    for (int lag = 1; lag <= std::min(64, box.height() / 2); ++lag) {
        const int at = outer - dy + sign * lag;
        if (at < body.top || at >= body.bottom) break;
        int i = 0;
        while (i < depth && same(partial.image, outer + sign * i, latest, at + sign * i)) ++i;
        if (i == depth && ++matches > 1) return false;
    }
    if (matches != 1) return false;
    // A shifting footer, a popup or any conflict in the shared article
    // leaves the shorter, already confirmed coverage intact.
    for (int y = down ? box.top : edge; y < (down ? edge : box.bottom); ++y) {
        const int a = y + total;
        if (a >= body.top && a < body.bottom && !same(before.image, a, latest, y)) return false;
        const int b = y + dy;
        if (b >= body.top && b < body.bottom && std::abs(b - outer) >= depth &&
            !same(partial.image, b, latest, y)) return false;
    }
    if (!recovered_movement({before.image, body}, {latest, body}, box.offset(0, -body.top), total)) return false;
    const auto refreshed = scroll_detail::moving_context_rows(before.view(), latest, total, {});
    if ((down ? refreshed.bottom : refreshed.top) != edge) return false;
    if (down) rows.bottom = edge;
    else rows.top = edge;
    return true;
}

// A uniform crop cannot establish motion. Remember only distances verified
// by two different positions of the surrounding article, never image data.
bool blank_rows(const scroll_detail::ContextRows& image, int begin, int end, uint32_t color) {
    if (begin < 0 || end > image.height() || begin >= end) return false;
    const auto* first = image.row(begin);
    return std::all_of(first, first + static_cast<size_t>(end - begin) * image.width(),
                       [=](uint32_t pixel) { return pixel == color; });
}

void note_blank_motion(scroll_detail::ContextSample& sample, const scroll_detail::ContextRows& incoming,
                       const scroll_detail::MotionEvidence& motion, int previous_step) {
    auto& run = sample.blank;
    const auto band = incoming.source_band();
    const int dy = motion.dy.value_or(0);
    if (!dy || !previous_step || (dy > 0) != (previous_step > 0)) {
        run = {};
        return;
    }
    if (run.band != band || std::abs(dy) < std::abs(run.distance)) run = {};
    if (dy == run.distance) return;
    const auto view = sample.view(band);
    const auto box = view.selection;
    const int delta = std::abs(dy - run.distance);
    if (box.height() < 48 || delta < 6 || delta * 4 > box.height() * 3 ||
        !motion.spans_article || !motion.spans_overlap || motion.touches_selection) return;
    const auto& base = view.image;
    const auto color = base.row(box.top)[0];
    // Verify all the whitespace which the two windows can see in common,
    // including the rows between the original and the new selection.
    if (!blank_rows(base, dy > 0 ? box.top : 0, dy > 0 ? base.height() : box.bottom, color) ||
        !blank_rows(incoming, box.top - std::max(dy, 0), box.bottom - std::min(dy, 0), color)) return;
    const auto& upper = dy > 0 ? base : incoming;
    const auto& lower = dy > 0 ? incoming : base;
    const int distance = std::abs(dy);
    const auto* first = upper.row(distance);
    if (!std::equal(first, first + static_cast<size_t>(base.height() - distance) * base.width(), lower.row(0))) {
        const auto header = scroll_detail::late_header_match(base, incoming, &motion);
        if (!header || header->overlap_top > box.top - std::max(dy, 0)) return;
    }
    run = {band, dy, run.distance != 0};
}

// A long blank margin can leave one third of an otherwise
// exact overlap without a single landmark. Recheck the measured step across
// the part containing ink. Still require every shared pixel under the header.
bool printed_overlap(const scroll_detail::ContextView& view, const scroll_detail::ContextRows& incoming, int dy,
                     uint32_t color) {
    const auto& base = view.image;
    const int h = base.height(), w = base.width(), distance = std::abs(dy);
    const auto& upper = dy > 0 ? base : incoming;
    const auto& lower = dy > 0 ? incoming : base;
    if (distance < 6 || distance > h * 2 / 3 || h > scroll_detail::ContextKeyCache::max_rows) return false;
    int first = h - distance;
    while (first > 0) {
        const auto* row = upper.row(first - 1 + distance);
        if (!std::equal(row, row + w, lower.row(first - 1))) break;
        --first;
    }
    const int start = first;
    int last = h - distance;
    while (first < last && blank_rows(lower, first, first + 1, color)) ++first;
    while (first < last && blank_rows(lower, last - 1, last, color)) --last;
    if (last - first < std::max(96, (h - distance) / 5)) return false;
    const auto trim = [&](const scroll_detail::ContextRows& image) {
        return scroll_detail::ContextRows(image.source, {0, image.top + first, w, image.top + last + distance});
    };
    const auto a = trim(base);
    const auto checked = scroll_detail::measure_motion(a, trim(incoming), a.bounds());
    if (checked.dy != dy || !checked.spans_article || !checked.spans_overlap) return false;
    if (!start) return true;
    const auto header = scroll_detail::late_header_match(base, incoming, &checked);
    return header && header->overlap_top <= view.selection.top - std::max(0, dy);
}

std::optional<scroll_detail::ContextTravel> leave_blank(const scroll_detail::ContextSample& sample,
                                                        const scroll_detail::ContextRows& incoming,
                                                        const scroll_detail::MotionEvidence& motion) {
    if (!motion.dy || !*motion.dy || motion.touches_selection) return {};
    const auto view = sample.view(incoming.source_band());
    const auto& run = sample.blank;
    const auto box = view.selection;
    const int dy = *motion.dy, distance = std::abs(dy), h = incoming.height();
    const int margin = dy > 0 ? h - box.bottom : box.top;
    if (box.height() < 48 || margin >= distance || distance > (dy > 0 ? box.top : h - box.bottom)) return {};
    const auto color = view.image.row(box.top)[0];
    if (!blank_rows(view.image, dy > 0 ? box.top : 0, dy > 0 ? h : box.bottom, color)) return {};
    const int delta = distance - std::abs(run.distance);
    const bool crossed = run.confirmed && run.band == incoming.source_band() && (dy > 0) == (run.distance > 0) &&
        motion.spans_overlap && motion.spans_article && distance > box.height() && delta >= 6 && delta * 4 <= box.height() * 3;
    // The whole gap and the still visible part of the last blank crop must
    // match. Only newly exposed rows may carry the next paragraph.
    const int exposed = crossed ? delta : std::min(box.height(), distance - margin);
    const int begin = dy > 0 ? box.top - dy : box.top + exposed;
    const int end = dy > 0 ? box.bottom - exposed : box.bottom - dy;
    if (!blank_rows(incoming, begin, end, color)) return {};
    int printed = 0;
    for (int y = dy > 0 ? end : box.top; y < (dy > 0 ? box.bottom : begin); ++y) {
        const auto* row = incoming.row(y);
        if (std::count_if(row, row + box.width(), [=](uint32_t p) { return p != color; }) >= 4) ++printed;
    }
    if (printed < 6 || (!crossed && !printed_overlap(view, incoming, dy, color))) return {};
    Image gap;
    if (distance > box.height()) gap = Image(box.width(), distance - box.height(), color);
    return scroll_detail::ContextTravel{dy, {}, std::move(gap), {}};
}

// A short crop may cross a toolbar wider than the ordinary frame detector
// allows. Only trim a bar that is identical all the way to the capture edge
// and has a sharp boundary across both frames. A blank paragraph alone
// must not shorten the document.
scroll_detail::Margins context_bar(const scroll_detail::ContextView& prior, const scroll_detail::ContextRows& next) {
    const auto& image = prior.image;
    const auto& selection = prior.selection;
    const int width = image.width(), h = image.height();
    const auto edge = [&](bool bottom) {
        const int outer = bottom ? h - selection.bottom : selection.top;
        const int limit = std::min(selection.height() / 2, selection.height() - 48);
        const auto row = [=](int index) { return bottom ? h - 1 - index : index; };
        int count = 0;
        for (; count <= limit; ++count) {
            const int y = row(outer + count);
            if (!std::equal(image.row(y), image.row(y) + width, next.row(y))) break;
        }
        if (!count || count > limit || count + outer < 9) return 0;
        for (int i = 0; i < outer; ++i) {
            const int y = row(i);
            if (!std::equal(image.row(y), image.row(y) + width, next.row(y))) return 0;
        }
        const auto* bar = image.row(row(outer + count - 1));
        const int y = row(outer + count);
        const auto* first = image.row(y);
        const auto* second = next.row(y);
        int boundary = 0;
        for (int x = 0; x < width; ++x) boundary += first[x] != bar[x] && second[x] != bar[x];
        return boundary * 4 >= width * 3 ? count : 0;
    };
    return {edge(false), edge(true)};
}
} // namespace

// A composition can reach the narrow band next to the outline one frame
// after the article. Repair only the most recent extension. Its replacement
// must already be present at the verified displacement in the earlier
// clean capture, including a guard band beyond the outside edge.
bool ScrollStitcher::repair_delayed_edge(Image& capture, Image& pixels, Rect selected) {
    constexpr int rim = 8, guard = 16;
    if (!motion_ || !undo_context_ || undo_.empty() || fragment_ || previous_is_reconstructed_ ||
        !obscured_.empty() || lost_ || width_ < 96 || undo_context_->position + motion_ != position_ ||
        undo_context_->selection != selected || undo_context_->image.bounds() != capture.bounds() ||
        context_->gutters.left || context_->gutters.right) return false;
    const bool down = motion_ > 0;
    const int step = std::abs(motion_);
    const auto& prior = undo_.back().span;
    if (height_ - step < 32 ||
        (down ? (position_ != span_.last || position_ - step != prior.last || reached_end_.confirmed)
              : (position_ != span_.first || position_ + step != prior.first || reached_start_.confirmed))) return false;
    const int seam = down ? selected.bottom : selected.top;
    const int top = seam - rim, bottom = seam + rim;
    const int first = down ? selected.top : selected.top - guard;
    const int last = down ? selected.bottom + guard : selected.bottom;
    const int h = capture.height();
    if (first + motion_ < 0 || last + motion_ > h) return false;
    const auto& partial = context_->image;
    const auto same = [&](int y, int end) {
        if (y >= end) return true;
        const auto* row = partial.row(y);
        return std::equal(row, row + static_cast<size_t>(end - y) * width_, capture.row(y));
    };
    // Most incoming frames are actual scrolls. Reject them after a
    // single middle row, before comparing the rest of either frame.
    const int middle = selected.top + height_ / 2;
    if (!same(middle, middle + 1) || same(top, bottom) || !same(0, top) || !same(bottom, h)) return false;
    const auto margins = panels_.repair_insets(width_, position_, position_ + height_);
    if (margins.left || margins.right) return false;
    const auto* row = capture.row(first);
    if (!std::equal(row, row + static_cast<size_t>(last - first) * width_, undo_context_->image.row(first + motion_)) ||
        !recovered_movement(undo_context_->image, capture, selected, motion_)) return false;
    const auto rows = scroll_detail::moving_context_rows(undo_context_->view(), capture, motion_, {});
    if (rows.top > first || rows.bottom < last) return false;
    const int start = down ? selected.bottom - step : selected.top;
    const auto strip = strips_.find(down ? prior.last + height_ : position_);
    if (strip == strips_.end() || strip->second.height() != step) return false;
    auto saved = strip->second.pixels();
    if (!std::equal(saved.begin(), saved.end(), partial.row(start))) return false;

    previous_.emplace(std::move(pixels));
    std::copy_n(capture.row(start), saved.size(), saved.begin());
    context_ = scroll_detail::ContextSample{std::move(capture), selected, position_, {}, {}, rows, rows};
    ++edge_revision_;
    // A wheel already pushed against this same edge. Require two new
    // steady checks, but don't ask the user to repeat that gesture.
    const auto edge = down ? ScrollEdge::End : ScrollEdge::Start;
    if (edge_push_ && edge_push_->start.position == position_ && edge_push_->start.edge == edge)
        begin_edge_push(edge);
    else cancel_edge_push();
    return true;
}

// A reconstructed crop has no repeated toolbar, so a short overlap
// after undo can be ambiguous. Reuse the view about to be discarded
// only if its selected tail still equals the entire removed strip.
// The undo stack itself keeps no additional image data.
void ScrollStitcher::retain_removed_view(const UndoStep& step) {
    const int rows = step.suffix.rows;
    if (!rows || !context_ || context_->position != position_ || position_ != span_.last ||
        step.span.last + rows != position_ || rows > height_ || fixed_.top || fixed_.bottom) return;
    const auto strip = strips_.find(step.span.last + height_);
    if (strip == strips_.end() || strip->second.height() != rows) return;
    const auto pixels = strip->second.pixels();
    const auto crop = context_->selection;
    if (!std::equal(pixels.begin(), pixels.end(), context_->image.row(crop.bottom - rows))) return;
    removed_view_.emplace(RemovedView{std::move(context_->image), crop, step.suffix});
}

std::optional<scroll_detail::ContextTravel> ScrollStitcher::repeated_view(const Image& capture, Rect selected) {
    if (!removed_view_) return {};
    const auto removed = std::move(*removed_view_);
    removed_view_.reset();
    if (selected != removed.selection || capture.bounds() != removed.image.bounds() ||
        !std::ranges::equal(capture.pixels(), removed.image.pixels())) return {};
    const auto& suffix = removed.suffix;
    scroll_detail::ContextTravel result{suffix.rows, suffix.panels, {}, {}};
    result.directory_end = suffix.directory_end;
    result.visible_suffix = true;
    result.extension = capture.crop({0, selected.bottom - suffix.rows, width_, selected.bottom});
    return result;
}

ScrollStep ScrollStitcher::ingest_capture(Image capture, Rect selected, Rect alignment) {
    if (alignment.empty()) alignment = capture.bounds();
    if (intersect(alignment, selected) != selected || intersect(capture.bounds(), alignment) != alignment) {
        note_edge_alignment(ScrollStep::LostOverlap);
        return ScrollStep::LostOverlap;
    }
    if (selected.empty() || intersect(capture.bounds(), selected) != selected) {
        reset_context();
        note_edge_alignment(ScrollStep::LostOverlap);
        return ScrollStep::LostOverlap;
    }
    if (selected == capture.bounds()) return ingest_view(std::move(capture), true);
    if (whole_view_) reset_context();
    const auto band = scroll_axes(selected, axis_);
    if (band.left || band.right != scroll_axes(capture.bounds(), axis_).right)
        return ingest(capture.crop(selected));
    // Context matching, edge checks and undo all operate in row coordinates.
    if (axis_ == ScrollAxis::Horizontal) capture = transpose(capture);
    selected = band;
    alignment = scroll_axes(alignment, axis_);
    if (alignment.left || alignment.right != capture.width()) alignment = selected;
    auto pixels = capture.crop(selected);
    if (context_ && (context_->selection != selected || context_->image.bounds() != capture.bounds())) reset_context();
    const bool same_geometry = context_ && context_->position == position_;
    const auto prior_position = position_;
    const bool prior_aligned = edge_aligned_;
    const bool can_recover = !prior_aligned && !previous_is_reconstructed_ && !fragment_ &&
                             !fixed_.top && !fixed_.bottom && obscured_.empty();
    const bool can_verify_context = same_geometry && !fixed_.top && !fixed_.bottom && floating_overlays_.empty();
    const bool same_selection = can_verify_context &&
        std::equal(pixels.pixels().begin(), pixels.pixels().end(), context_->image.row(selected.top));
    if (can_verify_context && prior_aligned && repair_delayed_edge(capture, pixels, selected))
        return ScrollStep::Revisited;
    if (can_verify_context && edge_aligned_ && !fragment_ && !same_selection &&
        partial_border_update(context_->image, capture, selected))
        return ScrollStep::Unchanged;
    // Extra rows can complete a confirmed edge but cannot vote for a displacement.
    auto travel = repeated_view(capture, selected);
    scroll_detail::ContextKeyCache keys;
    const scroll_detail::ContextRows incoming(capture, alignment, &keys);
    // After losing alignment, a blank or periodic selection may recur
    // at a different position. Do not attach that frame's surroundings
    // to the old coordinate, even if the crop itself is byte-identical.
    if (same_selection && !prior_aligned && has_scrolled_ && alignment != selected) {
        const auto view = context_->view(alignment);
        if (scroll_detail::measure_motion(view.image, incoming, view.selection).dy) {
            note_edge_alignment(ScrollStep::LostOverlap);
            return ScrollStep::LostOverlap;
        }
    }
    const bool can_measure = !travel && alignment != selected && can_verify_context && !same_selection;
    const auto continued = can_measure ? continued_motion(pixels, &capture, alignment) : std::nullopt;
    if (can_measure && !continued) {
        if (const auto insets = panels_.context_insets(context_->image, selected, position_)) {
            const auto reference = context_->view(alignment);
            bool unresolved = false;
            if (!insets->left && !insets->right)
                travel = scroll_detail::tiled_gutter_travel(reference, incoming, unresolved);
            if (unresolved) {
                note_edge_alignment(ScrollStep::LostOverlap);
                return ScrollStep::LostOverlap;
            }
            if (!travel) travel = scroll_detail::context_travel(reference, incoming, *insets, span_.first == span_.last);
            if (!travel && (insets->left || insets->right))
                travel = scroll_detail::fixed_panel_travel(reference, incoming, *insets);
        }
    }
    // A torn read can lose the crop even though the last aligned window
    // still proves the fixed pane. Check both stationary sides and the
    // exposed article again. Use this travel to retain the recovered
    // body for subsequent wheel steps.
    if (can_measure && can_recover && !continued && !travel && lost_ && !context_->edge_body.empty()) {
        const auto sides = panels_.insets(width_, position_, position_ + height_);
        if ((sides.left || sides.right) && panels_.context_insets(context_->image, selected, position_))
            travel = panels_.beside_fixed_pane(*context_, incoming, sides);
    }
    // A short crop above a fixed footer may contain less article than a
    // wheel step. Keep its last verified page through a split repaint.
    const bool footer_sidebar = same_geometry && has_scrolled_ && alignment != selected && !fixed_.top &&
        fixed_.bottom * 2 >= height_ && position_ == span_.last && motion_ > 0 && !fragment_ &&
        !previous_is_reconstructed_ && floating_overlays_.empty() && obscured_.empty() && corner_notice_.empty() &&
        (panels_.confirmed_header(false) || panels_.confirmed_header(true));
    if (footer_sidebar && !prior_aligned && lost_ && lost_->ambiguous && !travel) {
        // Recheck the complete overlap using the established header,
        // directory and footer. Never stitch through the partial read.
        const auto sides = panels_.insets(width_, position_, position_ + height_ - fixed_.bottom);
        if ((sides.left > 0) != (sides.right > 0))
            travel = past_sidebar(context_->view(alignment), incoming, sides);
    }
    const bool at_edge = position_ == span_.first || position_ == span_.last;
    const bool may_stick = at_edge && can_measure && !continued && !fragment_;
    if (may_stick && !travel) travel = join_sticky_context(incoming);
    // Undo keeps a previously verified footer in the first view.
    const bool first_step = same_geometry && alignment != selected && span_.first == span_.last &&
                            !fixed_.top && !fragment_ && !previous_is_reconstructed_;
    if (first_step && !travel && sidebar_fling_) travel = join_sidebar_fling(incoming);
    ContextProbe probe{incoming};
    const auto step = [&] {
        if (continued)
            return commit(Frame(std::move(pixels), *previous_, *continued), position_ + *continued, nullptr, nullptr, &incoming);
        if (!travel) return ingest_selection(std::move(pixels), same_geometry ? &probe : nullptr);
        Frame current(std::move(pixels));
        if (fragment_length()) {
            if (const auto connected = bridge_fragment(current)) return *connected;
        }
        return commit(std::move(current), position_ + travel->dy, nullptr, &*travel, &incoming);
    }();
    note_edge_alignment(step);
    sticky_context_.reset();
    if (step == ScrollStep::LostOverlap) {
        const bool held = first_step && retain_sidebar_fling(&capture, alignment);
        if (!held && may_stick) remember_sticky_context(capture, probe);
    }
    // On the first wheel, rows outside the selection may repaint first. Keep
    // the starting context until the selected rows confirm an actual move.
    if (same_selection && !has_scrolled_ && (step == ScrollStep::Unchanged || step == ScrollStep::Revisited)) {
        if ((edge_push_ || initial_edge_) && scroll_detail::context_body_changed(context_->image, capture, capture.bounds())) {
            initial_edge_.reset();
            cancel_edge_push();
        }
        return step;
    }
    // The unchanged part of the original crop also bounds the pixels
    // available for edge completion. Scan them only once per sample.
    const auto unchanged_band = [&](Rect extent) {
        auto rows = selected;
        // A wider paragraph can repaint the gutter on its own. Trim
        // only where the previously moving body itself has changed.
        const auto pane = context_->edge_body;
        const auto unchanged = [&](int y) {
            const bool body = pane.top <= y && y < pane.bottom;
            const int left = body ? pane.left : 0, right = body ? pane.right : width_;
            return std::equal(capture.row(y) + left, capture.row(y) + right, context_->image.row(y) + left);
        };
        while (rows.top > extent.top && unchanged(rows.top - 1)) --rows.top;
        while (rows.bottom < extent.bottom && unchanged(rows.bottom)) ++rows.bottom;
        return rows;
    };
    Rect identical{};
    const auto may_have_moved = [&] {
        if (!same_selection) return scroll_detail::context_body_changed(context_->image, capture, alignment);
        identical = unchanged_band(unite(context_->moving_rows, alignment));
        return outside_motion_possible(context_->image, capture, alignment, identical);
    };
    const bool stationary = same_geometry && alignment != selected && step == ScrollStep::Unchanged && has_scrolled_;
    const bool outside_motion = stationary && may_have_moved();
    if (stationary && same_selection && prior_aligned && at_edge && !fragment_ && !previous_is_reconstructed_ &&
        undo_context_ && motion_ == position_ - undo_context_->position &&
        ((obscured_.empty() && corner_notice_.empty() && restore_margin_tile(*undo_context_, *context_, capture, identical)) ||
         (outside_motion && resolve_partial_context(*undo_context_, *context_, capture, alignment, identical)))) {
        ++edge_revision_;
        cancel_edge_push();
        return step;
    }
    if (outside_motion) {
        const auto view = context_->view(alignment);
        const auto motion = scroll_detail::measure_motion(view.image, incoming, view.selection);
        // A small animation above or below a stationary crop can have a
        // measurable displacement of its own. In a sparse frame require
        // movement across the overlap before retaining the old context.
        if (motion.dy && (!same_selection || motion.spans_overlap ||
                          scroll_detail::context_body_changed(context_->image, capture, alignment))) {
            // The body can cross a blank crop or repeat exactly while the
            // surrounding article scrolls. Keep the last aligned reference.
            if (same_selection && at_edge && !fragment_ && undo_context_ &&
                position_ - undo_context_->position == motion_ && !previous_is_reconstructed_)
                note_blank_motion(*context_, incoming, motion, motion_);
            ++edge_revision_;
            cancel_edge_push();
            context_->moving_rows = selected;
            context_->edge_body = {};
            return step;
        }
    }
    if (context_) context_->blank = {};
    if (step != ScrollStep::LostOverlap && step != ScrollStep::Limit) {
        if (travel) lost_.reset();
        const auto gutters = travel ? travel->gutters : same_geometry && step == ScrollStep::Unchanged
            ? context_->gutters : scroll_detail::PanelInsets{};
        std::shared_ptr<const scroll_detail::GutterSeed> seed;
        if (same_geometry && (gutters.left || gutters.right)) {
            seed = context_->seed;
            if (!seed && !context_->position) seed = scroll_detail::remember_gutter_seed(context_->view(alignment), gutters);
        }
        Rect moving_rows, edge_body;
        if (same_geometry) {
            if (position_ == prior_position && !context_->moving_rows.empty()) {
                edge_body = context_->edge_body;
                if ((edge_push_ || position_ == span_.first || position_ == span_.last) &&
                    scroll_detail::context_body_changed(context_->image, capture, edge_body)) {
                    ++edge_revision_;
                    cancel_edge_push();
                }
                // The strip can stay put while a menu or a loading indicator changes
                // the pixels outside it. Keep only the extension still visible.
                moving_rows = identical.empty() ? unchanged_band(context_->moving_rows) : intersect(identical, context_->moving_rows);
                if (footer_sidebar && stationary && prior_aligned &&
                    std::equal(capture.row(selected.top), capture.row(selected.top) + static_cast<size_t>(width_) * height_,
                               context_->image.row(selected.top))) {
                    // Only the surrounding rows changed. Limit edge repair
                    // to the common rows but keep the full matching anchor.
                    context_->moving_rows = moving_rows;
                    return step;
                }
            } else if (position_ != prior_position && floating_overlays_.empty() &&
                       (prior_aligned || travel || (can_recover && step == ScrollStep::Extended &&
                        recovered_movement(context_->image, capture, selected, position_ - prior_position)))) {
                const auto panels = panels_.repair_insets(width_, position_ + fixed_.top, position_ + height_ - fixed_.bottom);
                const scroll_detail::PanelInsets excluded{std::max(panels.left, gutters.left), std::max(panels.right, gutters.right)};
                const int dy = position_ - prior_position;
                moving_rows = scroll_detail::moving_context_rows(context_->view(), capture, dy, excluded,
                                                                 continued ? alignment : Rect{});
                // A blank line or repeated text can stop the row scan
                // just inside a toolbar. Prove the whole article now,
                // before any later repaint can hide conflicting pixels.
                const bool returned = edge_push_ && position_ == edge_push_->start.position &&
                                      (dy > 0) == (edge_push_->start.edge == ScrollEdge::Start);
                const bool start = returned ? edge_push_->start.edge == ScrollEdge::Start : dy < 0;
                if ((step == ScrollStep::Extended || returned) && !moving_rows.empty() &&
                    !excluded.left && !excluded.right && can_verify_context && !fragment_ &&
                    !previous_is_reconstructed_ && obscured_.empty() && corner_notice_.empty() &&
                    (start ? moving_rows.top > 12 : capture.height() - moving_rows.bottom > 12)) {
                    const auto body = scroll_detail::article_between_bars(context_->view(), capture, dy, moving_rows, returned);
                    if (!body.empty()) {
                        if (start) moving_rows.top = body.top;
                        else moving_rows.bottom = body.bottom;
                    }
                }
                if (!moving_rows.empty()) {
                    edge_body = {excluded.left, moving_rows.top, width_ - excluded.right, moving_rows.bottom};
                }
            }
        }
        if (same_geometry && at_edge && can_verify_context && !fragment_ && !previous_is_reconstructed_ &&
            undo_context_ && !moving_rows.empty() && !edge_body.left && edge_body.right == width_ &&
            !gutters.left && !gutters.right && obscured_.empty() &&
            (step == ScrollStep::Extended || (step == ScrollStep::Unchanged && same_selection)) &&
            recover_bar_margin(*undo_context_, *context_, capture, position_, moving_rows)) {
            edge_body = moving_rows;
        }
        if (initial_edge_ && position_ != prior_position) {
            const bool start = *initial_edge_ == ScrollEdge::Start;
            if (same_geometry && !moving_rows.empty() && start == (position_ > prior_position) &&
                std::abs(position_ - prior_position) >= 3 && std::abs(position_ - prior_position) < capture.height() / 2) {
                const Rect area = start ? Rect{0, moving_rows.top, width_, selected.top}
                                        : Rect{0, selected.bottom, width_, moving_rows.bottom};
                if (!area.empty() && fits_output(output_length() + area.height()))
                    (start ? reached_start_ : reached_end_) = Reached{true, context_->image.crop(area)};
            }
            initial_edge_.reset();
        }
        if (step == ScrollStep::Extended) {
            if (same_geometry && prior_aligned && !travel && !probe.partial_previous) repair_shifted_tile(capture, selected);
            // The next overshoot strip would replace the undo viewport at the original edge.
            // Keep it until this gesture settles so a clean return can verify the same rows.
            if (edge_push_ && !edge_push_->return_context && undo_context_ && undo_context_->position == edge_push_->extent)
                edge_push_->return_context = std::move(undo_context_);
            // Undo and rebound checks do not need a second motion index.
            if (context_) context_->keys.motion = {};
            // The repaired strips are now authoritative. Do not restore
            // the partially repainted viewport on the next undo.
            if (probe.partial_previous) undo_context_.reset();
            else undo_context_ = std::move(context_);
        }
        context_ = scroll_detail::ContextSample{std::move(capture), selected, position_, gutters, std::move(seed), moving_rows,
                                                edge_body, std::move(keys)};
        if (travel && travel->original_phase) scroll_detail::refresh_gutter_seed(*context_, alignment);
    }
    return step;
}

std::optional<scroll_detail::ContextBarTravel> ScrollStitcher::check_context(
    const Frame& current, ContextProbe& probe, const std::optional<scroll_detail::Match>& next,
    scroll_detail::PanelInsets insets, bool& conflicting) const {
    const auto& band = probe.band;
    const auto anchor = context_->view(band.source_band());
    const bool initial = span_.first == span_.last;
    const auto proposed = next ? std::optional{next->displacement} : std::nullopt;
    if (proposed && !*proposed) return {};
    const auto prior = undo_context_ ? &*undo_context_ : nullptr;
    if (floating_overlays_.empty() && !insets.left && !insets.right && (!next || (!next->panels[0] && !next->panels[1]))) {
        auto fixed = fixed_;
        if (initial) fixed = next ? next->fixed : scroll_detail::stationary_margins(*previous_, current);
        if (auto verified = scroll_detail::context_bar_travel(anchor, band, fixed, initial, proposed, conflicting))
            return verified;
        if (proposed && (initial || (!fixed.top && !fixed.bottom)))
            conflicting |= scroll_detail::context_rejects_step(anchor, band, *proposed, prior, lost_.has_value());
    }
    if (proposed && !fixed_.top && !fixed_.bottom && (insets.left || insets.right))
        conflicting |= scroll_detail::context_rejects_step(anchor, band, *proposed, prior, lost_.has_value(), insets);

    auto& motion = probe.motion;
    motion = scroll_detail::measure_motion(anchor.image, band, anchor.selection, proposed.value_or(0));
    if (!motion.dy && !proposed && prior && !initial && !fragment_ && floating_overlays_.empty() &&
        prior->selection == context_->selection && prior->image.bounds() == context_->image.bounds() &&
        position_ - prior->position == motion_ && position_ == (motion_ > 0 ? span_.last : span_.first)) {
        motion.dy = scroll_detail::continued_margin_step(prior->view(band.source_band()).image, anchor.image, band,
                                                        motion_, insets);
        motion.tracked_margin = motion.dy.has_value();
    }
    // Undoing the first step can preserve its original full capture.
    // Reuse it only when the entire restored selection still matches.
    const auto original_view = [&] {
        return !previous_is_reconstructed_ || (initial &&
            std::equal(previous_->image.pixels().begin(), previous_->image.pixels().end(),
                       anchor.image.row(anchor.selection.top)));
    };
    const auto shaded = [&]() -> std::optional<scroll_detail::ContextBarTravel> {
        // A prepend may only repaint the old top when it is the current
        // viewport. Returning through the verified canvas needs no repair.
        if (fixed_.top || fixed_.bottom || fragment_ || !floating_overlays_.empty() || !obscured_.empty() ||
            (proposed && proposed != motion.dy)) return {};
        if (!original_view()) return {};
        auto step = motion.dy;
        // A departing directory may outvote the article. Ask only the
        // previously verified article for a candidate, then check both
        // sides and all the shared pixels before committing.
        if (!step && (insets.left || insets.right) && !initial && !lost_ && edge_aligned_ &&
            anchor.selection.top > 0 && anchor.selection.bottom <= band.height() / 2)
            step = scroll_detail::column_displacement(anchor.image, band, insets.left, width_ - insets.right,
                                                       anchor.selection.bottom);
        if (!step || !*step || (position_ + *step < span_.first && position_ != span_.first)) return {};
        const int offset = position_ + *step;
        const bool extends = offset < span_.first || offset > span_.last;
        if (motion.dy && (initial || insets.left || insets.right)) {
            if (auto travel = scroll_detail::shaded_panel_travel(anchor, band, motion, insets, extends))
                return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
        }
        const Image* pending = lost_ ? &lost_->frame.image : nullptr;
        if (auto travel = scroll_detail::shadowed_window_travel(anchor, band, *step, insets, extends, pending))
            return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
        return {};
    };
    // A valid short step can still move the top of a known directory.
    // Confirm its stationary footer before committing the cropped match.
    if (motion.dy && (!proposed || proposed == motion.dy) && !fixed_.top && !fixed_.bottom &&
        !fragment_ && !previous_is_reconstructed_ && floating_overlays_.empty() && obscured_.empty() &&
        motion.spans_article && motion.spans_overlap && motion.touches_selection && (initial || insets.left || insets.right)) {
        if (auto travel = panels_.fixed_menu_footer(anchor, band, *motion.dy))
            return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    if (motion.dy && (!proposed || (fixed_.top && *motion.dy < 0 && proposed == motion.dy)) &&
        !initial && !fixed_.bottom && !fragment_ && !previous_is_reconstructed_ && !conflicting &&
        floating_overlays_.empty() && obscured_.empty() && (edge_aligned_ || (fixed_.top && lost_ && lost_->ambiguous)) &&
        motion.spans_overlap && motion.spans_article && motion.touches_selection &&
        position_ == (*motion.dy > 0 ? span_.last : span_.first)) {
        if (auto travel = panels_.clipped_header(anchor, band, *motion.dy, fixed_.top, conflicting))
            return scroll_detail::ContextBarTravel{fixed_, std::move(*travel)};
        if (conflicting) return {};
    }
    if (proposed) {
        if (motion.dy && *motion.dy != *proposed && (motion.touches_selection || !motion.proposed_supported))
            conflicting = true;
        if (lost_ && !motion.proposed_supported) conflicting = true;
        // A directory can make a few otherwise blank rows look stationary.
        // Prefer a fully verified, untrimmed body to that first estimate.
        const bool check_bar = initial && (next->panels[0] || next->panels[1]) &&
            (next->fixed.top || next->fixed.bottom) && motion.dy == proposed;
        if (!conflicting && !check_bar) {
            if (next->panels[0] || next->panels[1] || (*proposed < 0 && (insets.left || insets.right)))
                return shaded();
            return {};
        }
    }
    if (!motion.dy) return shaded();
    if (!floating_overlays_.empty() || fragment_length()) return {};
    if (!initial && !fixed_.top && !fixed_.bottom && motion.spans_article && motion.spans_overlap && !fragment_) {
        if (auto travel = panels_.released_directories(anchor, band, *motion.dy, position_ == span_.first))
            return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    const auto verify = [&](Margins fixed) -> std::optional<scroll_detail::ContextBarTravel> {
        auto body = context_->selection;
        body.top += fixed.top;
        body.bottom -= fixed.bottom;
        const auto panels = panels_.context_insets(context_->image, body, position_ + fixed.top);
        if (!panels) return {};
        if (auto travel = scroll_detail::measured_travel(anchor, band, motion, *panels, fixed))
            return scroll_detail::ContextBarTravel{fixed, std::move(*travel)};
        return {};
    };
    if (auto travel = verify(fixed_)) return travel;
    if (!fixed_.top && !fixed_.bottom && !fragment_ && obscured_.empty() && corner_notice_.empty() && original_view()) {
        if (!insets.left && !insets.right && ((!proposed && !conflicting) || proposed == motion.dy) &&
            motion.spans_article && std::abs(*motion.dy) >= std::max(48, anchor.selection.height() / 2)) {
            const auto article = scroll_detail::article_between_bars(anchor, band, *motion.dy);
            if (!article.empty()) {
                auto gap = scroll_detail::context_gap(anchor.image, band, anchor.selection, *motion.dy, article.bottom);
                return scroll_detail::ContextBarTravel{{}, {*motion.dy, {}, std::move(gap), {}}};
            }
        }
        if (!proposed && !conflicting) {
            if (auto travel = panels_.between_directories(anchor, band, motion, insets))
                return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
        }
    }
    // On a short selection the first wider line can enter in a single
    // step. Validate the new estimate without altering the saved menu.
    if (!proposed && !fixed_.top && !fixed_.bottom && (insets.left || insets.right) &&
        !previous_is_reconstructed_ && !fragment_ && edge_aligned_ && obscured_.empty() &&
        motion.spans_overlap && motion.spans_article && motion.touches_selection &&
        position_ == (*motion.dy > 0 ? span_.last : span_.first)) {
        const auto sides = panels_.wider_article(anchor, band, *motion.dy);
        if (sides) {
            if (auto travel = scroll_detail::measured_travel(anchor, band, motion, *sides, {}))
                return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
        }
    }
    if (auto travel = shaded()) return travel;
    if (!proposed && !fixed_.top && !fixed_.bottom && !insets.left && !insets.right &&
        !fragment_ && obscured_.empty() && original_view() &&
        position_ == (*motion.dy > 0 ? span_.last : span_.first)) {
        if (auto travel = scroll_detail::rasterized_margin_travel(anchor, band, motion))
            return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    if (!initial && !fixed_.top && !fixed_.bottom && !fragment_ && !previous_is_reconstructed_ &&
        position_ == (*motion.dy > 0 ? span_.last : span_.first)) {
        std::optional<scroll_detail::ContextTravel> travel;
        if (insets.left && insets.right) {
            travel = panels_.pinned_fling(anchor, band, motion);
            if (!travel && !conflicting && !proposed && !lost_ && edge_aligned_ && obscured_.empty())
                travel = scroll_detail::past_outer_bar(anchor, band, motion, insets);
        } else if (insets.left || insets.right) {
            if (!conflicting && !proposed && !lost_ && edge_aligned_ && obscured_.empty() &&
                motion_ && (*motion.dy > 0) == (motion_ > 0))
                travel = scroll_detail::past_shaded_bar(anchor, band, motion, insets);
        } else if (obscured_.empty()) {
            travel = scroll_detail::verified_margin_travel(anchor, band, motion);
            if (!travel && !proposed && !conflicting && motion_ && (*motion.dy > 0) == (motion_ > 0) &&
                prior && position_ - prior->position == motion_)
                travel = leave_blank(*context_, band, motion);
        }
        if (travel) return scroll_detail::ContextBarTravel{{}, std::move(*travel)};
    }
    if (initial) {
        const auto fixed = context_bar(anchor, band);
        if (fixed.top || fixed.bottom) {
            if (auto travel = verify(fixed)) return travel;
        }
        if (fixed.top && !fixed.bottom && !proposed && !conflicting && motion.spans_overlap && motion.spans_article &&
            motion.touches_selection && !previous_is_reconstructed_ && !lost_) {
            if (auto travel = scroll_detail::highlighted_directories(anchor, band, *motion.dy, fixed.top))
                return scroll_detail::ContextBarTravel{fixed, std::move(*travel)};
        }
    }
    return {};
}
} // namespace wsnip
