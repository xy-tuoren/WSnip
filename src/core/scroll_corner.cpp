#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iterator>

namespace wsnip {
namespace {
using namespace scroll_detail;
// Large corner notices have a uniform rim and their own stationary text.
// Search for a horizontal strip of padding shared by the two captures,
// then follow the inside edges to the top and bottom of the notice.
bool notice_face(const Image& a, const Image& b, Rect box) {
    const int w = box.width(), h = box.height();
    const int pad = std::max(3, std::min(w, h) / 16);
    const uint32_t paper = a.row(box.bottom - 2)[box.left + w / 2];
    Rect detail{};
    int lines = 0;
    for (int y = box.top; y < box.bottom; ++y) {
        const auto* old = a.row(y);
        const auto* now = b.row(y);
        const bool cap = y < box.top + pad || y >= box.bottom - pad;
        const int left = box.left + (cap ? pad : 0);
        const int right = box.right - (cap ? pad : 0);
        if (!std::equal(old + left, old + right, now + left)) return false;
        if (y == box.top + 1 || y == box.bottom - 2) {
            if (!std::all_of(now + left, now + right, [=](uint32_t c) { return c == paper; })) return false;
        }
        if (cap) continue;
        if (now[box.left + 1] != paper || now[box.right - 2] != paper) return false;
        int first = right, last = left;
        for (int x = left; x < right; x += 2) {
            if (now[x] == paper) continue;
            int difference = 0;
            for (int bit : {0, 8, 16})
                difference = std::max(difference, std::abs(int((now[x] >> bit) & 255u) - int((paper >> bit) & 255u)));
            if (difference >= 40) { first = std::min(first, x); last = x; }
        }
        if (last - first >= w / 8) {
            ++lines;
            detail = unite(detail, {first, y, last + 1, y + 1});
        }
    }
    return lines >= std::max(8, h / 16) && detail.width() >= w / 3 && detail.height() >= h / 4;
}

Rect notice_box(const Image& a, const Image& b) {
    const int w = a.width(), h = a.height();
    if (w < 240 || h < 180 || h > ContextKeyCache::max_rows || a.bounds() != b.bounds()) return {};
    const int stride = std::clamp(h / 256, 1, 6);
    for (bool right : {false, true}) {
        const int at = right ? w - 1 - w / 8 : w / 8;
        int attempts = 0;
        for (int y = h - 3; y > h * 3 / 4 && attempts < 8; y -= stride) {
            const auto* old = a.row(y);
            const auto* now = b.row(y);
            const auto paper = old[at];
            const auto filled = [&](int x) { return old[x] == paper && now[x] == paper; };
            if (!filled(at) || filled(right ? w - 1 : 0) || filled(w / 2)) continue;
            int l = at, r = at + 1;
            while (l && filled(l - 1)) --l;
            while (r < w && filled(r)) ++r;
            if (r - l < w / 6 || (right ? l < w / 2 : r > w / 2)) continue;
            ++attempts;
            const int pad = std::max(3, (r - l) / 40);
            const auto inside = [&](int row) {
                for (int x : {l + pad, r - 1 - pad})
                    if (a.row(row)[x] != paper || b.row(row)[x] != paper) return false;
                return true;
            };
            int top = y, bottom = y + 1;
            while (top && inside(top - 1)) --top;
            while (bottom < h && inside(bottom)) ++bottom;
            if (bottom - top < h / 6 || h - bottom > h / 7 || top < h / 2 || bottom == h) continue;
            const auto wall = [&](int x) {
                for (int k = 1; k <= 9; ++k) {
                    const int yy = top + (bottom - top) * k / 10;
                    if (a.row(yy)[x] != paper || b.row(yy)[x] != paper) return false;
                }
                return true;
            };
            while (l && wall(l - 1)) --l;
            while (r < w && wall(r)) ++r;
            if (!l || r == w || (right ? l < w / 2 : r > w / 2)) continue;
            const Rect box{l, top, r, bottom};
            if (notice_face(a, b, box)) return box;
        }
    }
    return {};
}

bool unchanged_outside(const Image& a, const Image& b, Rect box) {
    for (int y = 0; y < a.height(); ++y) {
        const auto* old = a.row(y);
        const auto* now = b.row(y);
        if (y < box.top || y >= box.bottom) {
            if (!std::equal(old, old + a.width(), now)) return false;
        } else if (!std::equal(old, old + box.left, now) ||
                   !std::equal(old + box.right, old + a.width(), now + box.right)) return false;
    }
    return true;
}

// Check article strokes that are visible in both views. A competing
// scroll inside the card, or a moving demo confined to a few rows, is
// insufficient. Never count the card's stationary text as page evidence.
bool supports_step(const Frame& a, const Frame& b, Rect box, int top, int step, int previous) {
    const Frame& upper = step > 0 ? a : b;
    const Frame& lower = step > 0 ? b : a;
    const int h = a.image.height(), w = scrollbar_start(a.image.width());
    const int distance = std::abs(step), bottom = h - distance, height = bottom - top;
    if (!distance || distance > box.top - top || height < 80) return false;
    std::array<int, bands> hits{}, above{}, still{};
    int first = bottom, last = top, count = 0, high = 0, unmatched = 0;
    for (int lane = 0; lane < bands; ++lane) {
        const bool covered = lane * w / bands < box.right && (lane + 1) * w / bands > box.left;
        const int end = covered ? box.top - distance : bottom;
        for (int y = top + 1; y < end; ++y) {
            const auto& now = lower.rows[y][lane];
            if (now.range < 24 || now.hash == lower.rows[y - 1][lane].hash) continue;
            const bool aligned = now.hash == upper.rows[y + distance][lane].hash;
            if (now.hash == upper.rows[y][lane].hash) {
                still[lane] += !aligned;
                continue;
            }
            if (!aligned) { ++unmatched; continue; }
            ++hits[lane];
            ++count;
            if (y + distance < box.top) { ++above[lane]; ++high; }
            first = std::min(first, y);
            last = std::max(last, y);
        }
    }
    int across = 0, moving = 0, middle = 0, stationary = 0;
    for (int lane = 0; lane < bands; ++lane) {
        moving += hits[lane] >= 5;
        middle += hits[lane] >= 5 && lane >= bands / 4 && lane < bands * 3 / 4;
        stationary += still[lane] >= 6;
        const bool over_card = box.left > w / 2 ? lane >= bands * 5 / 8 : lane < bands * 3 / 8;
        across += over_card && above[lane] >= 5;
    }
    if (count < 80 || high < 32 || !middle || moving < 5 || stationary >= 2 ||
        unmatched > (step == previous ? 3 : 2) * count) return false;
    return last - first >= height / 3 || (across >= 2 && moving >= 7 && last - first >= height / 6);
}

std::optional<int> article_step(const Frame& a, const Frame& b, Rect box, int top, int previous) {
    const int w = a.image.width();
    const int left = box.left > w / 2 ? 0 : box.right;
    const int right = box.left > w / 2 ? box.left : w;
    const Rect strip{0, 0, w, box.top};
    const ContextRows u{a.image, strip}, v{b.image, strip};
    const std::array candidates{
        measure_motion(a.image, b.image, b.image.bounds()).dy,
        column_displacement(a.image, b.image, left, right, top, 8, 0),
        column_displacement(u, v, 0, w, top, 8, 0),
        column_displacement(u, v, box.left, box.right, top, 8, 0),
        column_displacement(u, v, left, right, top, 8, 0)
    };
    std::optional<int> result;
    for (auto it = candidates.begin(); it != candidates.end(); ++it) {
        const int step = it->value_or(0);
        if (!step || std::find(candidates.begin(), it, *it) != it) continue;
        if (!supports_step(a, b, box, top, step, previous)) continue;
        if (result) return {}; // Two independently plausible motions.
        result = step;
    }
    return result;
}

} // namespace

// Locate a seam shared with the actual canvas above the occluded area.
// Patching only the card can split a changing title at its vertical edge.
std::optional<Rect> ScrollStitcher::notice_patch(const Image& next, Rect box, int top, int advance) const {
    const int earliest = top + advance;
    const int threshold = std::clamp(height_ / 100, 3, 16);
    int start = box.top, run = 0;
    for (int y = box.top - 1; y >= earliest; --y) {
        const auto* previous = body_row(span_.last + y);
        const auto* now = next.row(y - advance);
        if (!previous) return {};
        if (std::equal(previous, previous + width_, now)) {
            if (++run >= threshold) break;
        } else {
            run = 0;
            start = y;
        }
    }
    if (run < threshold) return {};
    int left = box.left, right = box.right;
    for (int y = start; y < height_; ++y) {
        const auto* previous = body_row(span_.last + y);
        const auto* now = next.row(y - advance);
        if (!previous) return {};
        for (int x = 0; x < left; ++x) if (now[x] != previous[x]) { left = x; break; }
        for (int x = width_ - 1; x >= right; --x) if (now[x] != previous[x]) { right = x + 1; break; }
    }
    if (static_cast<size_t>(right - left) * (height_ - start) > undo_pixel_budget / sizeof(uint32_t)) return {};
    return Rect{left, start - advance, right, height_};
}

std::optional<ScrollStep> ScrollStitcher::follow_notice(Frame& current, const std::optional<scroll_detail::Match>& normal) {
    const bool initial = span_.first == span_.last;
    const auto& a = *previous_;
    const auto& b = current;
    Rect box = corner_notice_;
    if (box.empty()) {
        if (!initial || fixed_.bottom) return {};
        box = notice_box(a.image, b.image);
        if (box.empty()) return {};
    } else if (!notice_face(a.image, b.image, box)) {
        // Closing the notice exposes real content without moving the page.
        // The overwritten part of the previous endpoint is already saved
        // by the last extension. A dismissal needs no new undo step.
        if (position_ != span_.last || fixed_.top > box.top || !unchanged_outside(a.image, b.image, box) ||
            notice_face(b.image, b.image, box)) return {};
        for (int y = box.top; y < box.bottom; ++y)
            if (!body_row(position_ + y)) return {};
        for (int y = box.top; y < box.bottom; ++y) {
            const int doc = position_ + y;
            auto& [first, strip] = *std::prev(strips_.upper_bound(doc));
            std::copy_n(b.image.row(y) + box.left, box.width(), strip.row(doc - first) + box.left);
        }
        corner_notice_ = {};
        previous_is_reconstructed_ = false;
        previous_.emplace(std::move(current));
        lost_.reset();
        ++edge_revision_;
        return ScrollStep::Revisited;
    }
    const int top = initial ? scroll_detail::stationary_margins(a, b).top : fixed_.top;
    const auto step = article_step(a, b, box, top, motion_);
    if (!step || (normal && normal->displacement && normal->displacement != *step)) {
        if (normal && !normal->displacement) return {};
        lost_.emplace(UnplacedFrame{std::move(current)});
        return ScrollStep::LostOverlap;
    }
    const int offset = position_ + *step;
    if (exceeds_limit(offset)) return ScrollStep::Limit;
    scroll_detail::ContextTravel travel{*step, {}, {}, {}};
    if (offset > span_.last) {
        // Copy the newly visible article from above the notice. The new
        // frame supplies the complete notice at the end of the document.
        // Only overwritten pixels count against the existing undo budget.
        const auto patch = notice_patch(current.image, box, top, offset - span_.last);
        if (!patch) {
            lost_.emplace(UnplacedFrame{std::move(current)});
            return ScrollStep::LostOverlap;
        }
        travel.corner_patch = *patch;
    }
    if (initial && top) configure_margins({top, 0});
    corner_notice_ = box;
    lost_.reset();
    return commit(std::move(current), offset, nullptr, &travel);
}

} // namespace wsnip
