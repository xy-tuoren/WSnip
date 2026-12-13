#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace wsnip {
namespace {
int difference(uint32_t first, uint32_t second) {
    int total = 0;
    for (int shift : {0, 8, 16})
        total += std::abs(static_cast<int>((first >> shift) & 255) - static_cast<int>((second >> shift) & 255));
    return total;
}

struct Thumb { int inset, length; };

// Measure the actual rail in physical pixels. A rail that blends into
// the article has no trustworthy boundary, so don't trim in that case.
int rail_width(const uint32_t* row, int width) {
    const int limit = std::min(48, width / 4);
    int count = 1;
    while (count <= limit && difference(row[width - 1], row[width - 1 - count]) <= 6) ++count;
    return count >= 10 && count <= limit ? count : 0;
}

std::optional<Thumb> find_thumb(const Image& image, bool above, int rail, bool terminal) {
    const int w = image.width(), h = image.height();
    const int left = w - rail, center = left + rail / 2;
    const auto track = image.row(above ? 0 : h - 1)[w - 1];
    int start = -1, end = -1;
    for (int i = 0; i < h / 2; ++i) {
        if (terminal && start < 0 && i > rail / 3) return {};
        const auto* row = image.row(above ? i : h - 1 - i);
        if (difference(row[left], track) > 12 || difference(row[w - 1], track) > 12) return {};
        const auto pixel = row[center];
        if (difference(pixel, track) <= 12) continue;
        if (difference(pixel, track) <= 90 || difference(pixel, row[center - 1]) > 12 ||
            difference(pixel, row[center + 1]) > 12) return {};
        if (start < 0) start = i;
        else if (end != i) return {};
        end = i + 1;
    }
    if (start <= 0 || end >= h / 2 || end - start < std::max(16, rail)) return {};
    return Thumb{start, end - start};
}
} // namespace

void ScrollStitcher::repair_overlap(const Frame& frame, int offset, int visible_top) {
    const int top = offset + visible_top;
    const int bottom = offset + height_ - fixed_.bottom;
    // A pinned menu covers the right edge of earlier document rows.
    // Treating its letters as a fading thumb corrupts the pixels needed
    // when the user undoes the step that first pinned this directory.
    const int rail = width_ - scroll_detail::scrollbar_start(width_);
    const bool has_menu = panels_.repair_insets(width_, top, bottom).right >= rail;
    const auto start = strips_.upper_bound(top);
    for (auto it = start == strips_.begin() ? start : std::prev(start); it != strips_.end() && it->first < bottom; ++it) {
        const auto section_top = std::max(top, it->first);
        const auto section_end = std::min(bottom, it->first + it->second.height());
        for (int y = section_top; y < section_end; ++y) {
            if (has_menu && panels_.repair_insets(width_, y, y + 1).right >= rail) continue;
            scroll_detail::clean_scrollbar(it->second.row(y - it->first), frame.image.row(y - offset), width_, polarity_);
        }
    }
}

// An unusually wide thumb can extend past the matcher's normal right
// margin. Only overrule a supposed header ending exactly at that thumb
// if every article pixel in the entire overlap moved together.
bool ScrollStitcher::clipped_by_scrollbar(const Frame& frame, const scroll_detail::Match& match) const {
    const int distance = -match.displacement;
    if (axis_ != ScrollAxis::Vertical || !edge_aligned_ || position_ != span_.first || previous_is_reconstructed_ ||
        width_ < 64 || height_ < 128 || fixed_.top || fixed_.bottom || fragment_ || !obscured_.empty() ||
        !floating_overlays_.empty() || distance <= 0 || distance >= match.incoming_top ||
        match.incoming_top != match.overlap_top || match.panels[0] || match.panels[1]) return false;
    const auto& old = previous_->image;
    const auto& next = frame.image;
    const int rail = rail_width(next.row(0), width_);
    const int right = width_ - rail;
    if (!rail || right >= scroll_detail::scrollbar_start(width_) || rail_width(old.row(0), width_) != rail) return false;
    const auto a = find_thumb(old, true, rail, false);
    const auto b = find_thumb(next, true, rail, true);
    if (!a || !b || a->inset + a->length != match.incoming_top ||
        a->inset <= b->inset || a->length != b->length) return false;
    for (int y = 0; y < height_; ++y) {
        if (y >= distance && !std::equal(next.row(y), next.row(y) + right, old.row(y - distance))) return false;
        const int expected = y >= b->inset && y < b->inset + b->length ? y - b->inset + a->inset : 0;
        if (!std::equal(next.row(y) + right, next.row(y) + width_, old.row(expected) + right)) return false;
    }
    const auto proof = scroll_detail::measure_motion(old, next, next.bounds(), match.displacement);
    return proof.dy == match.displacement && proof.spans_overlap && proof.spans_article;
}

// Some controls animate their own return without sending mouse wheel
// messages. Remember only the measurements of a thumb that just reached
// the end. The peak's newly exposed pixels already live in the canvas.
void ScrollStitcher::remember_scrollbar(const Frame& frame, int offset) {
    scrollbar_edge_.reset();
    const bool above = offset < position_;
    if (!whole_view_ || axis_ != ScrollAxis::Vertical || width_ < 64 || height_ < 128 ||
        fixed_.top || fixed_.bottom || previous_is_reconstructed_ || fragment_ || !edge_aligned_ ||
        position_ != (above ? span_.first : span_.last) || std::abs(offset - position_) < 3) return;
    const int rail = rail_width(frame.image.row(above ? 0 : height_ - 1), width_);
    if (!rail) return;
    const auto tip = find_thumb(frame.image, above, rail, true);
    if (!tip) return;
    const auto prior = find_thumb(previous_->image, above, rail, false);
    if (!prior || std::abs(tip->length - prior->length) > 1 || prior->inset - tip->inset < 2) return;
    // The overlap repair can erase the earlier thumb while this step
    // is still provisional. Keep just the affected rail in the existing
    // rectangular undo slot. Never displace an illustration repair.
    auto& saved = undo_.back();
    if (!saved.previous_picture.empty() || static_cast<size_t>(rail) * height_ > undo_pixel_budget / sizeof(uint32_t)) return;
    Image strip(rail, height_);
    for (int y = 0; y < height_; ++y) {
        const auto* row = body_row(position_ + y);
        if (!row) return;
        std::copy_n(row + width_ - rail, rail, strip.row(y));
    }
    saved.picture_origin = {width_ - rail, position_};
    saved.previous_picture = std::move(strip);
    scrollbar_edge_ = ScrollbarEdge{above ? ScrollEdge::Start : ScrollEdge::End, position_, offset,
                                    rail, tip->inset, tip->length, prior->inset - tip->inset};
}

bool ScrollStitcher::visual_rebound_matches() const {
    if (!scrollbar_edge_ || !edge_aligned_ || !previous_ || previous_is_reconstructed_ ||
        fragment_ || undo_.empty() || !floating_overlays_.empty() || !obscured_.empty()) return false;
    const auto& tip = *scrollbar_edge_;
    const bool above = tip.edge == ScrollEdge::Start;
    const int sign = above ? -1 : 1;
    const int back = sign * (tip.peak - position_);
    const int advance = sign * (position_ - tip.prior);
    const auto prior = undo_.back().span;
    if (back <= 0 || back > height_ / 8 || advance <= 0 ||
        tip.peak != (above ? span_.first : span_.last) || tip.prior != (above ? prior.first : prior.last) ||
        std::abs(tip.movement - advance * tip.length / height_) > 2 + tip.movement / 5) return false;
    const auto& current = previous_->image;
    const auto handle = find_thumb(current, above, tip.rail, true);
    if (!handle || handle->length != tip.length || handle->inset != tip.inset) return false;

    // A real reversal moves the thumb or uncovers article detail. Reject
    // even a single tick next to the track or a rule across the page. Only
    // a continuous window border visible in both frames may be skipped.
    const int outside = above ? 0 : height_ - 1;
    const auto* first = body_row(tip.peak + outside);
    if (!first) return false;
    const auto paper = first[width_ / 2];
    const int right = width_ - tip.rail;
    // A single solid divider can be the entire outlying strip. Its
    // color must also occur across the page at the settled edge.
    int background = 0;
    for (int i = 0; i < 8; ++i) {
        const auto* row = current.row(outside - sign * i);
        for (int x = right / 4; x < right - right / 4; ++x)
            background += difference(row[x], paper) <= 6;
    }
    if (background < right) return false;
    for (int i = 0; i < back; ++i) {
        const int y = outside - sign * i;
        const auto* peak = body_row(tip.peak + y);
        const auto* now = current.row(y);
        if (!peak) return false;
        int x = 0;
        while (x < width_ / 16 && difference(peak[x], paper) > 6 && peak[x] == now[x] &&
               peak[x] == first[x] && peak[x] == current.row(outside - sign * 7)[x]) ++x;
        for (; x < right; ++x) if (difference(peak[x], paper) > 6) return false;
    }
    // The overlapping body must identify this exact return. Do not let
    // a stationary animation or a partially presented frame discard rows.
    for (int i = 0; i < height_ - back; ++i) {
        const int y = above ? i : i + back;
        const auto* row = body_row(position_ + y);
        if (!row || !std::equal(row, row + right, current.row(y))) return false;
    }
    return true;
}

std::optional<ScrollEdge> ScrollStitcher::begin_visual_rebound() {
    if (edge_push_ || !visual_rebound_matches()) return {};
    const auto& tip = *scrollbar_edge_;
    edge_push_ = EdgePush{{tip.edge, tip.peak, edge_revision_}, tip.prior,
                          tip.edge == ScrollEdge::Start ? span_.last : span_.first};
    edge_push_->visual = true;
    return tip.edge;
}
} // namespace wsnip
