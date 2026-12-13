#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cstdlib>

namespace wsnip {
bool scroll_detail::banner_boundary(const ContextRows& a, const ContextRows& b, int y) {
    const int w = a.width();
    const auto* row = a.row(y);
    if (!std::equal(row, row + w - 1, row + 1)) return false;
    int boundary = 0;
    for (int x = 0; x < w; ++x)
        boundary += a.row(y - 1)[x] != row[x] && b.row(y - 1)[x] != row[x];
    return boundary * 4 >= w * 3;
}

namespace {
// A flat stretch of whitespace or a repeated horizontal rule cannot
// establish a fixed footer. Look for a stable block of detail below it.
bool fixed_content(const scroll_detail::Frame& a, const scroll_detail::Frame& b, int top) {
    const int w = a.image.width(), h = a.image.height();
    const auto pixels = static_cast<size_t>(h - top) * w;
    if (!std::equal(a.image.row(top), a.image.row(top) + pixels, b.image.row(top))) return false;
    int marked = 0;
    for (int y = top + 1; y < h; ++y) {
        int letters = 0;
        for (int x = 1; x + 1 < scroll_detail::bands; ++x)
            letters += a.rows[y][x].range >= 32 && a.rows[y - 1][x].hash != a.rows[y][x].hash;
        if (letters >= 2 && ++marked >= 6) return true;
    }
    return false;
}

// A large solid banner can win the ordinary vote for zero movement.
// Keep at least 48 article rows. The banner must have its own lettering,
// a full-width boundary and identical pixels all the way to the window edge.
int banner_edge(const scroll_detail::ContextView& prior, const scroll_detail::ContextRows& next,
                const scroll_detail::Frame& before, const scroll_detail::Frame& after) {
    const auto& a = prior.image;
    const auto crop = prior.selection;
    const int w = a.width();
    for (int y = a.height() - 1; y >= crop.top + 48; --y) {
        const auto* row = a.row(y);
        if (!std::equal(row, row + w, next.row(y))) break;
        if (y <= crop.bottom - crop.height() / 2 && banner_boundary(a, next, y) &&
            fixed_content(before, after, y - crop.top)) return y;
    }
    return 0;
}

// Even a strong measurement outside a very short selection is insufficient
// if the user has selected a stationary pane or a single blinking caret.
bool moving_above_banner(const scroll_detail::ContextRows& a, const scroll_detail::ContextRows& b, Rect body) {
    int changed = 0;
    const int spread = std::max(16, body.width() / 16);
    for (int y = body.top; y < body.bottom; ++y) {
        const auto* old = a.row(y);
        const auto* now = b.row(y);
        int first = body.right, count = 0;
        for (int x = body.left; x < body.right; ++x) {
            if (old[x] == now[x]) continue;
            first = std::min(first, x);
            if (++count >= 4 && x - first >= spread) {
                if (++changed >= 4) return true;
                break;
            }
        }
    }
    return false;
}

// When a menu reaches the end of its sticky range it first moves only
// a fraction of the page step. Only the rows still covered by that
// menu should be suppressed. Verify the sidebar separately from the
// article, including the part between two disjoint selections.
bool follow_banner_menu(const scroll_detail::ContextRows& a, const scroll_detail::ContextRows& b,
                        Rect body, int first, int from, int position, scroll_detail::ContextTravel& travel) {
    const bool right = travel.panels.right > 0;
    const int x = right ? body.right : 0, end = right ? a.width() : body.left;
    const int dy = travel.dy, distance = std::abs(dy);
    const auto agrees = [&](int shift, int begin, int stop) {
        const auto& upper = dy > 0 ? a : b;
        const auto& lower = dy > 0 ? b : a;
        for (int y = begin; y < stop; ++y)
            if (!std::equal(upper.row(y) + x, upper.row(y) + end, lower.row(y - shift) + x)) return false;
        return true;
    };
    if (agrees(0, std::min(from - distance, body.top), body.bottom)) return true;
    if (agrees(distance, from, body.bottom)) {
        travel.panels = {};
        return true;
    }
    const auto shift = scroll_detail::column_displacement(a, b, x, end, first);
    if (!shift || !*shift || (*shift > 0) != (dy > 0) || std::abs(*shift) >= distance) return false;
    if (dy > 0) {
        if (!agrees(*shift, from, body.bottom)) return false;
        travel.directory_end = position + dy + body.height() - *shift;
    } else {
        // At the top a card may disappear as the directory unpins.
        // Leave the selected rows untouched and never use that card
        // to supply unobserved text in the gap.
        if (distance <= body.height()) return false;
        int matched = 0, earliest = body.bottom, latest = first;
        for (int y = first - *shift; y < body.bottom; ++y) {
            const auto* row = b.row(y);
            if (!std::equal(row + x, row + end, a.row(y + *shift) + x) ||
                std::equal(row + x, row + end, b.row(y - 1) + x) ||
                std::equal(row + x, row + end, a.row(y) + x)) continue;
            ++matched;
            earliest = std::min(earliest, y);
            latest = y;
        }
        if (matched < 16 || latest - earliest < 64) return false;
        travel.directory_heads[right] = position + dy + body.height();
    }
    return true;
}

// Save the original prefix only once, even if a moving shadow is refreshed
// several times before the next strip is added.
void replace_bar(const Image& frame, int start, Image& bar, Image* previous) {
    int rows = bar.height();
    while (rows && std::equal(bar.row(rows - 1), bar.row(rows - 1) + bar.width(), frame.row(start + rows - 1))) --rows;
    if (!rows) return;
    if (previous && rows > previous->height()) {
        auto saved = bar.crop({0, 0, bar.width(), rows});
        const auto original = previous->pixels();
        if (!original.empty()) std::copy(original.begin(), original.end(), saved.row(0));
        *previous = std::move(saved);
    }
    std::copy_n(frame.row(start), static_cast<size_t>(bar.width()) * rows, bar.row(0));
}
} // namespace

namespace scroll_detail {
// Before a new footer covers the bottom of a directory, the preceding
// viewport can already have seen the entire menu. Find the unique partial
// movement and verify every visible pixel in both stopped views. Use the
// existing candidate path so the two sides retain independent anchors.
void ScrollPanels::before_footer(const Image& previous, const Image& current, Rect body,
                                 const PanelGaps& gaps, int origin, int travel, const std::map<int, Image>& strips) {
    const int width = previous.width(), height = previous.height() - body.top;
    if (travel <= 0 || body.height() >= height || strips.empty()) return;
    for (int side : {0, 1}) {
        const auto& gap = gaps[side];
        if (!gap || gap->tentative || panels_[side].anchor || pending_[side]) continue;
        const int x = side ? gap->first - 1 : 0;
        const int end = side ? width : gap->last + 1;
        if (x < 0 || end > width || end - x < 16 || end - x > width / 2) continue;
        const int left = side ? 1 : 0, right = end - x - (side ? 0 : 1);
        Image early(end - x, height);
        int copied = 0;
        auto it = strips.upper_bound(origin);
        if (it == strips.begin()) continue;
        for (--it; it != strips.end() && copied < height; ++it) {
            const auto& strip = it->second;
            const int y = origin + copied - it->first;
            if (y < 0 || y >= strip.height()) break;
            for (int i = y; i < strip.height() && copied < height; ++i)
                std::copy_n(strip.row(i) + x, end - x, early.row(copied++));
        }
        if (copied != height) continue;
        const auto settled = previous.crop({x, body.top, end, body.bottom});
        const auto shift = column_displacement({early, {0, 0, early.width(), body.height()}}, settled, left, right, 0);
        if (!shift || *shift <= 0 || *shift >= travel || *shift + body.height() > height) continue;
        bool aligned = true;
        for (int y = 0; aligned && y < body.height(); ++y) {
            const auto* row = settled.row(y);
            aligned = std::equal(row + left, row + right, current.row(body.top + y) + x + left) &&
                      std::equal(row + left, row + right, early.row(y + *shift) + left);
        }
        if (aligned) pending_[side] = Candidate{*gap, {0, origin, width, origin + height}, origin, std::move(early), {}};
    }
}

void ScrollPanels::expose_footer_rows(int first, int end) {
    for (auto& panel : panels_) {
        if (panel.anchor && panel.end == first) panel.end = end;
    }
}
} // namespace scroll_detail

// When a card appears in a blank margin, a disjoint step may have
// borrowed the top of that card along with the missing article rows.
// Mask just those borrowed pixels once two views prove it stayed put.
int ScrollStitcher::banner_card_prefix(const scroll_detail::ContextRows& a, const scroll_detail::ContextRows& b,
                                        Rect side, uint32_t paper) const {
    const int gap = motion_ - side.height();
    if (gap < 4 || motion_ > side.top || position_ != span_.last || !undo_context_ || undo_.empty() ||
        undo_context_->position != undo_.back().span.last || position_ - motion_ != undo_context_->position ||
        undo_context_->selection != context_->selection || undo_context_->image.bounds() != a.source.bounds()) return 0;
    const auto& earlier = undo_context_->image;
    for (int y = side.top; y < side.bottom; ++y) {
        const auto* old = earlier.row(y + a.top);
        if (!std::all_of(old + side.left, old + side.right, [paper](auto c) { return c == paper; })) return 0;
    }
    for (int y = side.top - motion_; y < side.bottom; ++y) {
        const auto* row = a.row(y) + side.left;
        if (!std::equal(row, row + side.width(), b.row(y) + side.left) ||
            std::count(row, row + side.width(), paper) * 4 > side.width()) return 0;
        if (y >= side.top - gap && y < side.top) {
            const auto* saved = body_row(position_ + y - side.top);
            if (!saved || !std::equal(row, row + side.width(), saved + side.left)) return 0;
        }
    }
    return gap;
}

// The alignment band above the selection can connect consecutive slivers
// of text. Pixels behind the banner are never used to establish movement.
std::optional<ScrollStep> ScrollStitcher::follow_banner(Frame& frame, const scroll_detail::ContextRows& band,
                                                        const std::optional<scroll_detail::Match>& candidate,
                                                        scroll_detail::PanelInsets panels) {
    using namespace scroll_detail;
    if (height_ < 96 || width_ < 160 || band.height() > ContextKeyCache::max_rows ||
        band.top + band.height() != band.source.height() || (panels.left && panels.right)) return {};
    const auto prior = context_->view(band.source_band());
    auto crop = prior.selection;
    if (crop.top <= height_ || crop.bottom < band.height() * 3 / 4) return {};
    const int edge = banner_edge(prior, band, *previous_, frame);
    const auto pause = [&]() -> std::optional<ScrollStep> {
        lost_.emplace(UnplacedFrame{std::move(frame), true});
        return ScrollStep::LostOverlap;
    };
    if (!edge) {
        if (fixed_.bottom && footer_rule_ && fixed_.bottom * 2 >= height_) return pause();
        return {};
    }
    const Margins margins{0, crop.bottom - edge};
    if (fixed_.bottom && margins.bottom != fixed_.bottom) return pause();
    const bool initial = span_.first == span_.last;
    const auto& anchor = prior.image;
    const int first = anchor.height() / 3;
    crop.bottom = edge;
    if (edge - first < 64) return {};
    const auto motion = measure_motion(anchor, band, prior.selection);
    // A return through the captured article can cross the point where
    // a menu stopped scrolling. Ignore only previously observed columns.
    if (motion.dy && motion.spans_article) {
        const int target = position_ + *motion.dy;
        if (target >= span_.first && target <= span_.last) {
            const auto stored = panels_.insets(width_, target, target + crop.height());
            panels.left = std::max(panels.left, stored.left);
            panels.right = std::max(panels.right, stored.right);
        }
    }
    PanelColors background{};
    if (!panels.left && !panels.right) {
        for (bool right : {false, true}) {
            auto& side = right ? panels.right : panels.left;
            const auto found = fixed_directory(anchor, band, crop, first, edge, 0, right,
                {.background = &background[right], .trim_blank = true, .clipped_by_banner = true});
            if (found && *found >= width_ / 12) side = *found;
        }
    }
    if (panels.left && panels.right) return pause();
    const Rect body{panels.left, crop.top, width_ - panels.right, edge};
    if (body.width() <= width_ / 2 || !moving_above_banner(anchor, band, body)) return pause();
    const auto trim = [&](const ContextRows& image) {
        return ContextRows(image.source, {0, image.top, width_, image.top + edge});
    };
    const auto a = trim(anchor), b = trim(band);
    auto step = motion.dy;
    const bool has_menu = panels.left || panels.right;
    if (!step || !motion.spans_article) {
        // The pane and the article can move by two different amounts.
        // An established panel permits measuring three separate article
        // columns, with no votes at all from the competing side.
        if (!has_menu || initial) return pause();
        const int third = body.width() / 3;
        step = column_displacement(a, b, body.left + third, body.right - third, first);
    }
    if (!step || !*step) return pause();
    const int dy = *step, offset = position_ + dy;
    const int distance = std::abs(dy);
    if (first + distance > edge - 64) return pause();
    if (exceeds_limit(offset)) return ScrollStep::Limit;
    std::optional<ContextTravel> travel;
    if (!has_menu && motion.spans_overlap && motion.touches_selection &&
        (!candidate || !candidate->displacement || candidate->displacement == dy))
        travel = measured_travel(prior, band, motion, {}, margins);
    if (!travel) {
        const int from = std::max(first + distance, edge - std::max(192, 2 * body.height()));
        const auto& upper = dy > 0 ? a : b;
        const auto& lower = dy > 0 ? b : a;
        for (int y = from; y < edge; ++y)
            if (!std::equal(upper.row(y) + body.left, upper.row(y) + body.right, lower.row(y - distance) + body.left))
                return pause();
        if (!moving_article_sides(a, b, body.left, body.right, first, dy)) return pause();
        travel = ContextTravel{dy, panels, {}, {}};
        travel->background = background;
        if (offset >= span_.first && offset <= span_.last) {
            for (int y = 0; y < crop.height(); ++y) {
                const auto* stored = body_row(offset + y);
                if (!stored || !std::equal(stored + body.left, stored + body.right, frame.image.row(y) + body.left))
                    return pause();
            }
            travel->panels = {};
        } else if (has_menu) {
            if (!follow_banner_menu(a, b, body, first, from, position_, *travel)) return pause();
            const bool right = panels.right > 0;
            if (dy > 0 && background[right] && !travel->directory_end) {
                const Rect menu{right ? body.right : 0, body.top, right ? width_ : body.left, body.bottom};
                travel->directory_prefix = banner_card_prefix(a, b, menu, *background[right]);
            }
        }
        travel->gap = context_gap(a, b, crop, dy, edge);
    }
    if (initial) {
        configure_margins(margins);
        footer_rule_ = margins.bottom;
    }
    lost_.reset();
    return commit(std::move(frame), offset, nullptr, &*travel, &band);
}

// When a footer appears during a capture, the preceding extension can
// already contain its first copy. Promote it only when both frames show
// the same footer and establish the article's motion independently.
std::optional<ScrollStep> ScrollStitcher::attach_footer(Frame& frame, const scroll_detail::ContextRows* band,
                                                          const std::optional<scroll_detail::Match>& candidate) {
    using namespace scroll_detail;
    const bool delayed = lost_ && !lost_->ambiguous && candidate && candidate->displacement > 0;
    if (fixed_.bottom || (!delayed && (!edge_aligned_ || lost_)) || fragment_ || position_ != span_.last ||
        position_ == span_.first || width_ < 160 || height_ < 192 || height_ > ContextKeyCache::max_rows ||
        strips_.empty()) return {};
    const auto& prior = delayed ? lost_->frame : *previous_;
    const auto& a = prior.image;
    const auto& b = frame.image;
    if (!std::equal(a.row(height_ - 1), a.row(height_ - 1) + width_, b.row(height_ - 1))) return {};
    const int rule = outer_bar(a, b, {}, {}, height_ / 4, true);
    if (rule < 18 || !fixed_content(prior, frame, height_ - rule)) return {};

    // Exclude a possible shadow before asking the moving article for a
    // displacement. The exact shadow extent is checked separately below.
    constexpr int guard = 16;
    const Rect visible{0, fixed_.top, width_, height_ - rule - guard};
    const ContextRows before(a, visible), after(b, visible);
    const auto motion = measure_motion(before, after, before.bounds());
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap || *motion.dy <= 0 ||
        visible.height() - *motion.dy < 64) return {};
    const int dy = *motion.dy;
    auto panels = panels_.insets(width_, position_ + fixed_.top, position_ + height_);
    const auto gaps = detect_panels(prior, frame, {fixed_.top, rule + guard}, dy);
    if (!panels.left && gaps[0]) panels.left = gaps[0]->last;
    if (!panels.right && gaps[1]) panels.right = width_ - gaps[1]->first;
    const int left = panels.left, right = width_ - panels.right;
    if ((right - left) * 2 <= width_ || !moving_article_sides(before, after, left, right, 0, dy)) return {};
    const int footer = outer_bar(a, b, motion, panels, height_ / 4, true);
    if (footer < rule || footer > rule + guard) return {};
    const int end = height_ - footer;
    for (int y = fixed_.top + dy; y < end; ++y)
        if (!std::equal(a.row(y) + left, a.row(y) + right, b.row(y - dy) + left)) return {};
    const auto in_article = [left, right](Rect r) { return r.right > left && r.left < right; };
    if (std::any_of(floating_overlays_.begin(), floating_overlays_.end(), in_article) ||
        std::any_of(obscured_.begin(), obscured_.end(), in_article)) return {};

    const Margins fixed{fixed_.top, footer};
    auto step = match(prior, frame, fixed, motion_, false, panels);
    if (!step || step->displacement != dy || step->stationary_page || step->incoming_top > fixed.top) return {};
    const int distance = delayed ? candidate->displacement : dy;
    if (delayed) {
        // The first view with the footer could not be placed. The second
        // one must agree with both it and the last clean article, at
        // complementary displacements. Leave the full old strip intact.
        const int first = distance - dy;
        if (first < footer || distance + fixed.top + 64 > height_ || candidate->stationary_page ||
            candidate->incoming_top > fixed.top || !step->panels[0] || !step->panels[1]) return {};
        const auto& clean = previous_->image;
        const auto initial = measure_motion(clean, a, clean.bounds());
        const auto total = measure_motion(clean, b, clean.bounds());
        if (initial.dy != first || total.dy != distance || !initial.spans_article || !total.spans_article ||
            !initial.spans_overlap || !total.spans_overlap) return {};
        for (int y = fixed.top + first; y < height_; ++y) {
            const auto* row = clean.row(y);
            if (!std::equal(row + left, row + right, a.row(y - first) + left) ||
                (y >= fixed.top + distance && !std::equal(row + left, row + right, b.row(y - distance) + left))) return {};
        }
    } else {
        // Never discard pixels from an earlier, unobstructed strip.
        const auto& tail = strips_.rbegin()->second;
        if (tail.height() < footer || strips_.rbegin()->first + tail.height() != position_ + height_ ||
            !std::equal(tail.row(tail.height() - footer), tail.row(tail.height() - footer) +
                        static_cast<size_t>(width_) * footer, a.row(end))) return {};
    }
    if (exceeds_limit(position_ + distance)) return ScrollStep::Limit;

    const int origin = delayed ? position_ : undo_.empty() ? position_ : undo_.back().span.last;
    const int travel = delayed ? distance - dy : position_ - origin;
    panels_.before_footer(a, b, {0, fixed.top, width_, end}, step->panels, origin + fixed.top, travel, strips_);
    footer_ = (delayed ? b : a).crop({0, end, width_, height_});
    footer_rule_ = rule;
    fixed_ = fixed;
    floating_overlays_.clear();
    obscured_.clear();
    if (!delayed) retain_body_span();
    lost_.reset();
    step->displacement = distance;
    const auto result = commit(std::move(frame), position_ + distance, &*step, nullptr, band, delayed ? footer : 0);
    undo_.back().footer = delayed ? UndoStep::Footer::NewlyVisible : UndoStep::Footer::AlreadyVisible;
    return result;
}

// Closing a banner can be the final click before export. The locked
// article has already matched every pixel. Refresh the same undo step.
bool ScrollStitcher::settle_footer(Image& frame) {
    if (position_ != span_.last || undo_.empty() || lost_ || fragment_ || previous_is_reconstructed_) return false;
    const int y = height_ - fixed_.bottom;
    if (std::equal(footer_.pixels().begin(), footer_.pixels().end(), frame.row(y))) return false;
    refresh_footer(frame, undo_.back());
    if (!footer_rule_) {
        strips_.emplace(position_ + y, frame.crop({0, y, width_, height_}));
        panels_.expose_footer_rows(position_ + y, position_ + height_);
        remember_strip(position_, position_ + y, position_ + height_);
    }
    account_latest_undo();
    previous_.emplace(std::move(frame));
    ++edge_revision_;
    cancel_edge_push();
    return true;
}

// The previous strip ends at the old bar. If a new verified position
// exposes these rows, extend the strip to the actual bottom of the frame.
// Otherwise keep just the changed prefix (usually the translucent shadow).
void ScrollStitcher::refresh_footer(const Image& frame, UndoStep& undo) {
    if (!footer_rule_) return;
    const int start = height_ - fixed_.bottom;
    const auto* line = footer_.row(fixed_.bottom - footer_rule_);
    const auto* current = frame.row(height_ - footer_rule_);
    int changed = 0;
    for (int x = 0; x < width_; ++x) changed += line[x] != current[x];
    if (changed * 4 >= width_ * 3) {
        undo.detached_rule = footer_rule_;
        const auto original = undo.previous_footer.pixels();
        if (!original.empty()) std::copy(original.begin(), original.end(), footer_.row(0));
        undo.previous_footer = std::move(footer_);
        footer_ = {};
        fixed_.bottom = 0;
        footer_rule_ = 0;
        return;
    }
    replace_bar(frame, start, footer_, &undo.previous_footer);
}

void ScrollStitcher::settle_rebound_bar(ScrollEdge edge) {
    if (!whole_view_ || !previous_) return;
    const bool start = edge == ScrollEdge::Start;
    auto& bar = start ? header_ : footer_;
    if (bar.empty()) return;
    auto* previous = undo_.empty() ? nullptr : start ? &undo_.back().previous_header : &undo_.back().previous_footer;
    replace_bar(previous_->image, start ? 0 : height_ - bar.height(), bar, previous);
    if (previous) account_latest_undo();
}

void ScrollStitcher::restore_bars(UndoStep& saved) {
    if (!saved.previous_header.empty())
        std::copy(saved.previous_header.pixels().begin(), saved.previous_header.pixels().end(), header_.row(0));
    if (saved.detached_rule) {
        footer_ = std::move(saved.previous_footer);
        fixed_.bottom = footer_.height();
        footer_rule_ = saved.detached_rule;
    } else if (!saved.previous_footer.empty()) {
        std::copy(saved.previous_footer.pixels().begin(), saved.previous_footer.pixels().end(), footer_.row(0));
    }
    if (saved.footer == UndoStep::Footer::None) return;
    if (saved.footer == UndoStep::Footer::AlreadyVisible) {
        const int split = saved.span.last + height_ - fixed_.bottom;
        crop_body(saved.span.first + fixed_.top, split);
        strips_.emplace(split, std::move(footer_));
    }
    footer_ = {};
    fixed_.bottom = 0;
    footer_rule_ = 0;
}
} // namespace wsnip
