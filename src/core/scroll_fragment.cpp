#include "core/scroll_stitcher.hpp"

#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace wsnip {
namespace {
using scroll_detail::Frame;
using scroll_detail::Margins;

// Compare only landmarks unique in each frame. Repeated list rows and solid
// fills cannot establish either end of a bridge on their own.
struct Evidence {
    int common{};
    int votes{};
    int shift{};
    bool conflict{};
    bool reliable() const { return votes >= 2 && !conflict; }
};

Evidence evidence(const Frame& a, const Frame& b, Margins fixed) {
    const Rect body{0, fixed.top, a.image.width(), a.image.height() - fixed.bottom};
    const auto first = scroll_detail::context_landmarks(a.image, body);
    const auto second = scroll_detail::context_landmarks(b.image, body);
    struct Pair { int a{}, b{}; };
    std::unordered_map<uint64_t, Pair> index;
    const auto remember = [](int& row, int y) { row = row ? -1 : y; };
    // The first row after a fixed toolbar has a predecessor outside the body.
    for (int y = body.top + 1; y < body.bottom; ++y) {
        if (first[y]) remember(index[first[y]].a, y);
        if (second[y]) remember(index[second[y]].b, y);
    }
    Evidence result;
    for (const auto& item : index) {
        const auto& rows = item.second;
        if (!rows.a || !rows.b) continue;
        ++result.common;
        if (rows.a < 0 || rows.b < 0) continue;
        const int dy = rows.a - rows.b;
        if (result.votes && result.shift != dy) result.conflict = true;
        ++result.votes;
        result.shift = dy;
    }
    return result;
}

bool exact_overlap(const Frame& a, const Frame& b, Margins fixed, int dy) {
    const int count = a.image.height() - fixed.top - fixed.bottom - std::abs(dy);
    if (count < scroll_detail::min_displacement_overlap) return false;
    return !std::memcmp(a.image.row(fixed.top + std::max(0, dy)), b.image.row(fixed.top + std::max(0, -dy)),
                        static_cast<size_t>(count) * a.image.width() * sizeof(uint32_t));
}
} // namespace

int ScrollStitcher::fragment_length() const {
    if (!fragment_ || fragment_->steps < 2 || std::abs(fragment_->tip) < height_ / 3) return 0;
    return viewport_length() + std::abs(fragment_->tip) + 2;
}

int ScrollStitcher::fragment_begin() const {
    return reached_start_.extra.height() + (fragment_->above ? fixed_.top : content_length() - fixed_.bottom);
}

const uint32_t* ScrollStitcher::fragment_row(int y) const {
    if (y >= 0 && y < viewport_length()) return fragment_->first.image.row(y + fixed_.top);
    const auto next = fragment_->strips.upper_bound(y);
    if (next == fragment_->strips.begin()) return nullptr;
    const auto& [start, image] = *std::prev(next);
    return y - start < image.height() ? image.row(y - start) : nullptr;
}

bool ScrollStitcher::extend_fragment(const Frame& next, int dy) {
    const bool above = dy < 0;
    const int distance = std::abs(dy);
    const int body = viewport_length();
    if (span_.first == span_.last || distance * 4 > body * 3 || !floating_overlays_.empty() ||
        (above ? reached_start_ : reached_end_).confirmed) return false;
    if (fragment_ && (!fragment_->active || fragment_->above != above)) return false;
    const int tip = (fragment_ ? fragment_->tip : 0) + dy;
    if (!fits_output(main_length() + body + std::abs(tip) + 2)) return false;

    const auto& prior = lost_->frame;
    if (!exact_overlap(prior, next, fixed_, dy)) return false;
    const auto match = evidence(prior, next, fixed_);
    if (!match.reliable() || match.shift != dy) return false;
    if (!fragment_) {
        // Do not split at a weak or ambiguous overlap. The ordinary stitcher
        // keeps waiting for an unambiguous position in that case.
        if (evidence(*previous_, prior, fixed_).common) return false;
        fragment_.emplace(Fragment{std::move(lost_->frame), above, {}, 0, 0, true, Image(width_, 1, 0xff808080u)});
    }
    auto& part = *fragment_;
    const int start = above ? 0 : body - distance;
    const int top = fixed_.top + start;
    part.strips.emplace(tip + start, next.image.crop({0, top, width_, top + distance}));
    part.tip = tip;
    ++part.steps;
    return true;
}

// A single viewport can cover both sides even if its overlap with each
// separate page is too small to be recognized as a normal wheel step.
std::optional<ScrollStep> ScrollStitcher::bridge_fragment(Frame& current) {
    const bool above = fragment_->above;
    if (position_ != (above ? span_.first : span_.last)) return {};
    const auto near = evidence(*previous_, current, fixed_);
    if (!near.reliable() || !near.shift || (near.shift < 0) != above) return {};
    const auto far = evidence(current, fragment_->first, fixed_);
    if (!far.reliable() || !far.shift || (far.shift < 0) != above) return {};
    if (!exact_overlap(*previous_, current, fixed_, near.shift) ||
        !exact_overlap(current, fragment_->first, fixed_, far.shift)) return ScrollStep::LostOverlap;

    const int offset = position_ + near.shift;
    const int first = offset + far.shift;
    const int outer = first + fragment_->tip;
    if (!fits_output(main_length() + std::abs(outer - position_))) return ScrollStep::Limit;

    // Commit the bridge as a single undo operation. Never store separator
    // pixels in the document or use them to infer a future displacement.
    // Only the first detached viewport needs trimming. Move the other strips
    // directly into the main map, without allocating a copy of the whole tail.
    const int start = fixed_.top + (above ? 0 : viewport_length() - far.shift);
    const auto slice = Rect{0, start, width_, start + std::abs(far.shift)};
    auto part = std::move(*fragment_);
    fragment_.reset();
    lost_.reset();
    const auto step = commit(std::move(current), offset);
    if (step != ScrollStep::Extended) {
        fragment_.emplace(std::move(part));
        return step;
    }
    strips_.emplace(first + start, part.first.image.crop(slice));
    while (!part.strips.empty()) {
        auto strip = part.strips.extract(part.strips.begin());
        strip.key() += first + fixed_.top;
        strips_.insert(std::move(strip));
    }
    (above ? span_.first : span_.last) = outer;
    return ScrollStep::Extended;
}
} // namespace wsnip
