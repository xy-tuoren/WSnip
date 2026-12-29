#include "core/scroll_stitcher.hpp"

#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace wsnip {
namespace {
using Keys = std::span<const uint64_t>;

std::vector<uint64_t> landmarks(const Image& image, Rect band) {
    return scroll_detail::context_landmarks({image, band}, band);
}

// Only rows unique to both images vote for a displacement. Repeating items
// are still evidence against starting a new, disconnected portion of a page.
struct Evidence {
    int common{};
    int votes{};
    int shift{};
    bool conflict{};
    bool reliable() const { return votes >= 2 && !conflict; }
    bool outward(bool above) const { return reliable() && shift && (shift < 0) == above; }
};

// Index the incoming viewport once. Matching a long chain then only scans
// stored row keys, without a fresh hash table for every candidate edge.
class LandmarkIndex {
    struct Rows { int incoming{}, prior{}; };
    std::unordered_map<uint64_t, Rows> rows_;
    std::vector<Rows*> matches_;
public:
    explicit LandmarkIndex(Keys keys) {
        rows_.reserve(keys.size());
        // The first row depends on a predecessor outside the viewport.
        for (int y = 1; y < static_cast<int>(keys.size()); ++y) {
            if (!keys[y]) continue;
            auto& row = rows_[keys[y]].incoming;
            row = row ? -1 : y;
        }
    }

    bool overlaps(Keys prior) const {
        for (size_t i = 1; i < prior.size(); ++i)
            if (prior[i] && rows_.contains(prior[i])) return true;
        return false;
    }

    Evidence from(Keys prior) {
        matches_.clear();
        for (int y = 1; y < static_cast<int>(prior.size()); ++y) {
            if (!prior[y]) continue;
            const auto it = rows_.find(prior[y]);
            if (it == rows_.end()) continue;
            auto& pair = it->second;
            if (!pair.prior) matches_.push_back(&pair);
            pair.prior = pair.prior ? -1 : y;
        }
        Evidence result;
        result.common = static_cast<int>(matches_.size());
        for (auto* pair : matches_) {
            const int y = std::exchange(pair->prior, 0);
            if (y < 0 || pair->incoming < 0) continue;
            const int dy = y - pair->incoming;
            if (result.votes && result.shift != dy) result.conflict = true;
            ++result.votes;
            result.shift = dy;
        }
        return result;
    }

    Evidence to(Keys later) {
        auto result = from(later);
        result.shift = -result.shift;
        return result;
    }
};

bool exact_overlap(const Image& a, const Image& b, Rect band, int dy) {
    const int count = band.height() - std::abs(dy);
    if (count < scroll_detail::min_displacement_overlap) return false;
    return !std::memcmp(a.row(band.top + std::max(0, dy)), b.row(band.top + std::max(0, -dy)),
                        static_cast<size_t>(count) * band.width() * sizeof(uint32_t));
}
} // namespace

const uint32_t* ScrollStitcher::Fragment::row(int y) const {
    const auto next = strips.upper_bound(y);
    if (next == strips.begin()) return nullptr;
    const auto& [origin, image] = *std::prev(next);
    return y - origin < image.height() ? image.row(y - origin) : nullptr;
}

Keys ScrollStitcher::Fragment::viewport(int y, int body) const {
    return Keys(marks).subspan(y - std::min(0, tip), body);
}

bool ScrollStitcher::Fragment::matches(int from, const Image& image, Rect band, int dy) const {
    const int count = band.height() - std::abs(dy);
    if (count < scroll_detail::min_displacement_overlap) return false;
    for (int i = 0; i < count; ++i) {
        const auto* a = row(from + std::max(0, dy) + i);
        const auto* b = image.row(band.top + std::max(0, -dy) + i);
        if (!a || std::memcmp(a, b, band.width() * sizeof(uint32_t))) return false;
    }
    return true;
}

void ScrollStitcher::Fragment::append(const Image& image, Rect band, int dy, Keys keys) {
    const int distance = std::abs(dy);
    const int first = dy < 0 ? 0 : band.height() - distance;
    const int top = band.top + first;
    tip += dy;
    strips.emplace(tip + first, image.crop({0, top, band.width(), top + distance}));
    if (dy < 0) {
        marks.insert(marks.begin(), keys.begin(), keys.begin() + distance);
        // The old first row now has a visible predecessor.
        marks[distance] = keys[distance];
    } else {
        marks.insert(marks.end(), keys.begin() + first, keys.end());
    }
    ++steps;
}

void ScrollStitcher::FragmentSide::layout() {
    length = 0;
    for (auto& part : parts) {
        part.start = length;
        length += part.length();
    }
}

void ScrollStitcher::leave_fragment(bool following) {
    if (!fragment_length()) {
        fragment_.reset();
        return;
    }
    auto& chain = *fragment_;
    chain.following.reset();
    if (following && chain.focus && chain.focus->distance == fragment_length(chain.focus->above))
        chain.following = chain.focus->above;
    chain.candidate.reset();
    if (chain.focus) ++chain.revision;
    chain.focus.reset();
}

void ScrollStitcher::undo_fragment() {
    auto& chain = *fragment_;
    const auto& up = chain.upper.parts;
    const auto& down = chain.lower.parts;
    auto& side = chain.side(down.empty() || (!up.empty() && up.back().order > down.back().order));
    side.parts.pop_back();
    side.layout();
    leave_fragment(false);
}

// Unplaced frames remain provisional until two exact steps have moved at
// least a third of the selected viewport. Their pixels count against the
// same budget as the page, but do not become visible one step at a time.
std::optional<ScrollStep> ScrollStitcher::extend_fragment(const Frame& next, int dy) {
    const bool above = dy < 0;
    const int distance = std::abs(dy);
    const Rect band{0, fixed_.top, width_, height_ - fixed_.bottom};
    const bool pending = fragment_ && fragment_->candidate;
    // A missed repaint can leave less than a quarter of the viewport.
    // Only continue an already aligned candidate, with extra independent
    // row evidence and a byte-for-byte check of the entire overlap below.
    const bool narrow = distance * 4 > band.height() * 3;
    if (narrow && (!pending || band.height() - distance < std::max(32, band.height() / 6))) return {};
    if (span_.first == span_.last || !floating_overlays_.empty() ||
        (above ? reached_start_ : reached_end_).confirmed) return {};
    if (pending) {
        if ((fragment_->candidate->tip < 0) != above) return {};
    } else if (fragment_length(above)) {
        if (fragment_->following != above) return {};
    } else if (above ? motion_ >= 0 || position_ != span_.first : motion_ <= 0 || position_ != span_.last) {
        return {};
    }

    auto& prior = lost_->frame.image;
    if (!exact_overlap(prior, next.image, band, dy)) return {};
    auto first = landmarks(prior, band);
    const auto incoming = landmarks(next.image, band);
    LandmarkIndex latest(incoming);
    const auto match = latest.from(first);
    if (!match.reliable() || match.shift != dy || (narrow && match.votes < 3)) return {};
    const auto revisits_part = [&](const LandmarkIndex& index) {
        if (fragment_) {
            for (const auto* side : {&fragment_->upper, &fragment_->lower})
                for (const auto& part : side->parts) if (index.overlaps(part.marks)) return true;
        }
        return false;
    };
    if (revisits_part(latest)) return {};
    if (!pending) {
        const LandmarkIndex start(first);
        if (start.overlaps(landmarks(previous_->image, band)) || revisits_part(start)) return {};
    }
    const int additional = pending ? fragment_->candidate->length() : band.height() + 2;
    if (!fits_output(output_length() + additional + distance)) return ScrollStep::Limit;
    if (!fragment_) {
        fragment_.emplace();
        fragment_->separator = Image(width_, 1, 0xff808080u);
    }
    auto& chain = *fragment_;
    if (!pending) {
        chain.following.reset();
        auto& part = chain.candidate.emplace();
        part.marks = std::move(first);
        part.strips.emplace(0, band == prior.bounds() ? std::move(prior) : prior.crop(band));
    }
    auto& candidate = *chain.candidate;
    candidate.append(next.image, band, dy, incoming);
    if (candidate.steps >= 2 && std::abs(candidate.tip) >= height_ / 3) {
        auto& side = chain.side(above);
        candidate.order = ++chain.sequence;
        side.parts.push_back(std::move(candidate));
        chain.candidate.reset();
        side.layout();
        chain.focus = FragmentChain::Focus{above, side.length};
        ++chain.revision;
    }
    return ScrollStep::LostOverlap;
}

// Search each open gap once. A bridge must explain both adjacent viewports.
// The current frame may also make an exact step from a detached tip towards a
// wider gap, provided none of those pixels already belong to a different part.
std::optional<ScrollStep> ScrollStitcher::bridge_fragment(Frame& current) {
    const Rect band{0, fixed_.top, width_, height_ - fixed_.bottom};
    const int body = band.height();
    const auto keys = landmarks(current.image, band);
    LandmarkIndex incoming(keys);
    struct Proposal { bool above; size_t index; int step, beyond; };
    std::optional<Proposal> found;
    auto& chain = *fragment_;
    const auto conflict = [&] {
        leave_fragment(false);
        lost_.emplace(UnplacedFrame{std::move(current), true});
        return ScrollStep::LostOverlap;
    };
    for (bool above : {false, true}) {
        const auto& parts = chain.side(above).parts;
        if (parts.empty()) continue;
        for (size_t i = 0; i <= parts.size(); ++i) {
            const auto* outer = i == parts.size() ? nullptr : &parts[i];
            if (outer && outer->joined) continue;
            const auto beyond = outer ? incoming.to(outer->viewport(0, body)) : Evidence{};
            if (!i) {
                if (!beyond.common) continue;
                const int edge = above ? span_.first : span_.last;
                Image rebuilt;
                if (position_ != edge) rebuilt = known_frame(edge);
                const auto& anchor = position_ == edge ? previous_->image : rebuilt;
                const auto step = incoming.from(landmarks(anchor, band));
                if (!step.outward(above)) continue;
                if (found || !beyond.outward(above) || !exact_overlap(anchor, current.image, band, step.shift) ||
                    !outer->matches(0, current.image, band, -beyond.shift)) return conflict();
                found = Proposal{above, i, step.shift, beyond.shift};
                continue;
            }
            const auto& inner = parts[i - 1];
            const auto step = incoming.from(inner.viewport(inner.tip, body));
            if (!step.outward(above) && !(step.reliable() && !step.shift && !outer)) continue;
            if (!inner.matches(inner.tip, current.image, band, step.shift)) {
                if (beyond.outward(above)) return conflict();
                continue;
            }
            if (found) return conflict();
            if (beyond.common) {
                if (!beyond.outward(above) || !outer->matches(0, current.image, band, -beyond.shift)) return conflict();
                found = Proposal{above, i, step.shift, beyond.shift};
            } else if (std::abs(step.shift) * 4 <= body * 3) {
                found = Proposal{above, i, step.shift, 0};
            }
        }
    }
    if (!found) return {};
    const auto [above, index, step, beyond] = *found;
    if (beyond) return connect_fragments(current, above, index, step, beyond);

    auto& side = chain.side(above);
    auto& inner = side.parts[index - 1];
    for (const auto* other : {&chain.upper, &chain.lower})
        for (const auto& part : other->parts)
            if (&part != &inner && incoming.overlaps(part.marks)) return conflict();
    if (!fits_output(output_length() + std::abs(step))) return ScrollStep::Limit;
    if (step) {
        inner.append(current.image, band, step, keys);
        side.layout();
    }
    chain.candidate.reset();
    chain.following.reset();
    chain.focus = FragmentChain::Focus{above, inner.start + inner.length()};
    ++chain.revision;
    lost_.emplace(UnplacedFrame{std::move(current)});
    return ScrollStep::LostOverlap;
}

ScrollStep ScrollStitcher::connect_fragments(Frame& current, bool above, size_t index, int inner_step, int outer_step) {
    const int body = viewport_length();
    const int space = std::abs(inner_step) + std::abs(outer_step) - body;
    if (!fits_output(output_length() + space - 2)) return ScrollStep::Limit;
    if (index) {
        auto& side = fragment_->side(above);
        auto& outer = side.parts[index];
        if (space > 0) {
            const int begin = fixed_.top + body - std::abs(above ? outer_step : inner_step);
            outer.bridge = current.image.crop({0, begin, width_, begin + space});
        }
        const int distance = outer.start + std::abs(inner_step);
        outer.joined = space;
        side.layout();
        fragment_->candidate.reset();
        fragment_->following.reset();
        fragment_->focus = FragmentChain::Focus{above, distance};
        ++fragment_->revision;
        lost_.emplace(UnplacedFrame{std::move(current)});
        return ScrollStep::LostOverlap;
    }

    // Commit a main-page connection as one undo step. The new viewport is
    // now in the main map, so skip its overlap with the first detached frame.
    const int edge = above ? span_.first : span_.last;
    const bool revisiting = position_ != edge;
    auto chain = std::exchange(fragment_, std::nullopt);
    lost_.reset();
    const auto step = commit(std::move(current), edge + inner_step);
    if (step != ScrollStep::Extended) {
        fragment_ = std::move(chain);
        return step;
    }
    if (revisiting) motion_ = 0;
    auto& side = chain->side(above);
    side.parts.front().joined = std::abs(outer_step) - body;
    do {
        attach_fragment(side.parts.front(), above);
        side.parts.pop_front();
    } while (!side.parts.empty() && side.parts.front().joined);
    side.layout();
    if (chain->upper.length || chain->lower.length) {
        fragment_ = std::move(chain);
        leave_fragment(false);
    }
    return ScrollStep::Extended;
}

void ScrollStitcher::attach_fragment(Fragment& part, bool above) {
    const int body = viewport_length();
    const int cursor = above ? span_.first + fixed_.top : span_.last + height_ - fixed_.bottom;
    const int gap = part.link(), trim = part.trim();
    if (gap) strips_.emplace(above ? cursor - gap : cursor, std::move(part.bridge));
    const int base = above ? cursor - gap - (body - trim) : cursor + gap - trim;
    // Only the inward viewport can need cropping. Move all other strips
    // directly, even for a long chain reconnected by one final frame.
    while (!part.strips.empty()) {
        auto strip = part.strips.extract(part.strips.begin());
        if (!strip.key() && trim) {
            const int first = above ? 0 : trim;
            strip.mapped() = strip.mapped().crop({0, first, width_, first + body - trim});
            strip.key() = first;
        }
        strip.key() += base;
        strips_.insert(std::move(strip));
    }
    if (above) span_.first -= part.length();
    else span_.last += part.length();
}
} // namespace wsnip
