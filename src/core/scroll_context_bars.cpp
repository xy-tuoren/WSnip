#include "core/scroll_motion.hpp"
#include "core/scroll_panels.hpp"

#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
constexpr int max_shadow_rows = 16;

// A borderless bar can be present outside the crop. Only exclude a
// contiguous run of identical rows from the window edge, with actual
// lettering or icons spanning the bar. A blank margin is not a toolbar.
int stationary_toolbar(const ContextRows& a, const ContextRows& b, int available, bool bottom, int min_marks = 8) {
    const int w = a.width(), h = a.height();
    const auto row = [=](int i) { return bottom ? h - 1 - i : i; };
    int still = 0, marked = 0, left = w, right = 0;
    for (; still < std::min(available, h / 4); ++still) {
        const auto* line = a.row(row(still));
        if (!std::equal(line, line + w, b.row(row(still)))) break;
        if (!still) continue;
        const auto* prior = a.row(row(still - 1));
        int first = 0;
        while (first < w && prior[first] == line[first]) ++first;
        if (first == w) continue;
        int last = w;
        while (last > first && prior[last - 1] == line[last - 1]) --last;
        if (std::equal(line + 1, line + w, line)) continue;
        left = std::min(left, first);
        right = std::max(right, last);
        ++marked;
    }
    return marked >= min_marks && right - left >= w / 8 ? still : 0;
}

int bordered_toolbar(const ContextRows& a, const ContextRows& b, int available, bool bottom, int stretch) {
    const int w = a.width(), h = a.height();
    const auto row = [=](int i) { return bottom ? h - 1 - i : i; };
    // Sparse captions are evidence only in combination with a wide,
    // stationary color break and an independently verified article.
    const int still = stationary_toolbar(a, b, available, bottom, 3);
    if (still < 12 || stretch >= h - still) return 0;
    // Both views may start with the same run of white space or a
    // repeated glyph row. Keep that run on the article side.
    const auto* last = a.row(row(still - 1));
    for (int i = still; i >= std::max(12, still - 16); --i) {
        const auto* bar = a.row(row(i - 1));
        const auto* before = a.row(row(i + stretch));
        const auto* after = b.row(row(i));
        int border = 0;
        for (int x = 0; x < w; ++x) border += bar[x] != before[x] && bar[x] != after[x];
        if (border * 4 >= w * 3) return i;
        if (!std::equal(bar, bar + w, last)) break;
    }
    return 0;
}

// A shallow shadow may end with several rows rounded to the same
// shade. A wider run needs a continuous fade across two separate steps,
// with exactly the same pixels in both frames, including its curved ends.
bool shadow_tail(const ContextRows& a, const ContextRows& b, int outside, int edge, int inside) {
    const int w = a.width(), step = inside - edge;
    const auto from = a.row(outside)[w / 2], mid = a.row(edge)[w / 2], to = a.row(inside)[w / 2];
    if (from == mid || mid == to || (((from ^ mid) | (mid ^ to)) & 0xff000000u)) return false;
    for (int bit : {0, 8, 16}) {
        const auto channel = [bit](uint32_t c) { return static_cast<int>((c >> bit) & 255u); };
        const int first = channel(mid) - channel(from), last = channel(to) - channel(mid);
        if (first < 0 || last < 0 || first + last > 4) return false;
    }
    for (int y = outside; y != inside; y += step)
        if (!std::equal(a.row(y), a.row(y) + w, b.row(y))) return false;
    int faded = 0;
    for (int x = 0; x < w; ++x) {
        if (a.row(outside)[x] != from || a.row(inside)[x] != to || b.row(inside)[x] != to) continue;
        int y = outside + step;
        while (y != inside && a.row(y)[x] == mid) y += step;
        faded += y == inside;
    }
    return faded * 5 >= w * 4;
}

// A translucent toolbar can change on every scroll. A narrow stationary
// divider across the window still separates it from the article. Only look
// outside the selection and require different colors on both sides of the
// line in both frames. Never cut at an ordinary paragraph's blank row.
int outer_divider(const ContextRows& a, const ContextRows& b, int available, bool bottom) {
    const int w = a.width(), h = a.height();
    const auto row = [=](int i) { return bottom ? h - 1 - i : i; };
    for (int i = std::min(available, h / 4) - 1; i >= 1; --i) {
        const int y = row(i), inside = row(i + 1);
        const auto* edge = a.row(y);
        const auto color = edge[w / 2];
        if (b.row(y)[w / 2] != color || a.row(inside)[w / 2] == color || b.row(inside)[w / 2] == color) continue;
        int j = i - 1;
        while (j > 0 && j > i - 8 && a.row(row(j))[w / 2] == color && b.row(row(j))[w / 2] == color) --j;
        const int outside = row(j);
        if (a.row(outside)[w / 2] == color || b.row(outside)[w / 2] == color) continue;
        if (i - j > 4) {
            if (shadow_tail(a, b, outside, y, inside)) return i + 1;
            continue;
        }
        if (!std::equal(edge, edge + w, b.row(y))) continue;
        int separated = 0;
        for (int x = 0; x < w; ++x)
            separated += edge[x] == color && a.row(inside)[x] != color && b.row(inside)[x] != color &&
                         a.row(outside)[x] != color && b.row(outside)[x] != color;
        if (separated * 5 >= w * 4) return i + 1;
    }
    return 0;
}

// A neutral translucent rule multiplies all RGB channels (or their
// complements for a white rule) by the same factor. Intersect the integer
// alpha ranges consistent with rounding in every channel.
int rule_alpha(const uint32_t* shaded, const uint32_t* clear, int width, bool white = false) {
    int low = 1, high = 127, changed = 0;
    for (int x = 0; x < width; ++x) {
        if ((shaded[x] ^ clear[x]) & 0xff000000u) return -1;
        changed += shaded[x] != clear[x];
        for (int shift : {0, 8, 16}) {
            const unsigned invert = white ? 255u : 0u;
            const int base = ((clear[x] >> shift) & 255u) ^ invert;
            const int delta = base - static_cast<int>(((shaded[x] >> shift) & 255u) ^ invert);
            if (delta < 0) return -1;
            if (!base) continue;
            low = std::max(low, (255 * delta - 127 + base - 1) / base);
            high = std::min(high, (255 * delta + 127) / base);
            if (low > high) return -1;
        }
    }
    return low == high && changed * 4 >= width * 3 ? low : -1;
}
} // namespace

namespace {
// Text under a browser compositing layer can be rounded in either
// direction. Each changed sample must still sit on the same sharp edge.
// A single stray pixel or a different flat fill cannot establish this.
struct EdgeRounding {
    int lighter{}, darker{}, rows{}, last{-1};

    bool balanced() const { return lighter >= 8 && darker >= 8 && rows >= 4; }

    bool observe(const ContextRows& a, const ContextRows& b, Rect article, int dy, int x, int y) {
        const auto before = a.row(y + dy)[x], after = b.row(y)[x];
        if ((before ^ after) & 0xff000000u) return false;
        const auto channel = [](uint32_t value, int shift) { return static_cast<int>((value >> shift) & 255u); };
        for (int bit : {0, 8, 16})
            if (std::abs(channel(before, bit) - channel(after, bit)) > 1) return false;
        for (int v = y - 1; v <= y + 1; ++v) for (int u = x - 1; u <= x + 1; ++u) {
            if (!article.contains({u, v})) continue;
            const auto neighbor = a.row(v + dy)[u], other = b.row(v)[u];
            for (int bit : {0, 8, 16}) {
                const int contrast = channel(before, bit) - channel(neighbor, bit);
                if (std::abs(contrast) < 24 || std::abs(channel(neighbor, bit) - channel(other, bit)) > 2) continue;
                if (before < after) ++lighter; else ++darker;
                rows += y != last;
                last = y;
                return true;
            }
        }
        return false;
    }

    bool matches(const ContextRows& a, const ContextRows& b, Rect article, int dy, bool allow) {
        const auto limit = static_cast<int64_t>(article.width()) * article.height() / 64;
        for (int y = article.top; y < article.bottom; ++y) {
            const auto* prior = a.row(y + dy);
            const auto* next = b.row(y);
            if (std::equal(prior + article.left, prior + article.right, next + article.left)) continue;
            if (!allow) return false;
            for (int x = article.left; x < article.right; ++x) {
                if (prior[x] == next[x]) continue;
                if (lighter + darker >= limit || !observe(a, b, article, dy, x, y)) return false;
            }
        }
        return true;
    }
};

// A translucent shadow covers the first selected lines. The article and
// its directory have different reference rows. Both must remain recognizable
// under one faint tint, which must spread across the article and then fade.
bool shaded_prefix(const ContextRows& a, const ContextRows& b, Rect area, int dy, EdgeRounding& ink) {
    int direction = 0, run = 0, broad = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* clear = a.row(y + dy);
        const auto* now = b.row(y);
        const int limit = (y - area.top) * 2 < area.height() ? 16 : 3;
        int changed = 0;
        for (int x = 0; x < a.width(); ++x) {
            const bool article = x >= area.left && x < area.right;
            const auto pixel = article ? clear[x] : a.row(y)[x];
            if (pixel == now[x]) continue;
            if ((pixel ^ now[x]) & 0xff000000u) return false;
            for (int bit : {0, 8, 16}) {
                const int diff = static_cast<int>((pixel >> bit) & 255u) - static_cast<int>((now[x] >> bit) & 255u);
                if (!diff) continue;
                if (!direction) direction = diff < 0 ? -1 : 1;
                if (direction * diff > limit) return false;
                if (direction * diff < 0) {
                    if (!article || limit != 3 || !ink.observe(a, b, area, dy, x, y)) return false;
                    break;
                }
            }
            changed += article;
        }
        // For a small step the two shadows can cancel at the selection
        // boundary. Require several adjacent tinted rows in its upper half.
        if ((y - area.top) * 2 < area.height() && changed * 4 >= area.width() * 3)
            broad = std::max(broad, ++run);
        else run = 0;
    }
    return broad >= 3;
}
} // namespace

bool rounded_article(const ContextRows& upper, const ContextRows& lower, Rect overlap, int step) {
    if (step < 8 || overlap.top < step || upper.bounds() != lower.bounds() ||
        overlap.height() < 96 || overlap.width() < 128 || intersect(upper.bounds(), overlap) != overlap) return false;
    EdgeRounding ink;
    return ink.matches(upper, lower, overlap.offset(0, -step), step, true) && ink.balanced() &&
           distinct_moving_rows(upper, lower, overlap, step);
}

std::optional<ContextTravel> shaded_panel_travel(const ContextView& prior, const ContextRows& next,
                                                  const MotionEvidence& motion, PanelInsets known, bool extends) {
    const int w = prior.image.width(), h = prior.image.height();
    const auto crop = prior.selection;
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap ||
        prior.image.bounds() != next.bounds() || w < 160 || h > ContextKeyCache::max_rows ||
        crop.height() < 64 || crop.top < 8 || crop.bottom > h / 2 || (known.left && known.right)) return {};
    const bool down = *motion.dy > 0;
    const auto& image = down ? prior.image : next;
    const auto& lower = down ? next : prior.image;
    const int dy = std::abs(*motion.dy), top = crop.top + crop.height() / 4;
    if (dy < 8 || top > h / 4 || h - dy < crop.bottom + 48) return {};
    // Measure the side outside the shadow. It has to be stationary down
    // to the bottom of the frame, including all rows used for the gap.
    const auto left = fixed_directory(prior.image, next, crop, top, h, known.left, false, {.trim_blank = true});
    const auto right = fixed_directory(prior.image, next, crop, top, h, known.right, true, {.trim_blank = true});
    if (!left || !right || (*left > 0) == (*right > 0) || *left + *right < w / 12) return {};
    const int end = w - *right;
    EdgeRounding ink;
    if (!shaded_prefix(image, lower, {*left, crop.top, end, top}, dy, ink)) return {};
    // No output row comes from below the incoming selection. Check the
    // visible join plus another 48 rows before using the wider context for
    // column votes. A nearly blank selection requires the entire overlap.
    if (!motion.touches_selection && !known.left && !known.right) return {};
    const int bottom = motion.touches_selection ? crop.bottom + 48 : h - dy;
    const Rect article{*left, top, end, bottom};
    const bool allow_rounding = motion.touches_selection && (known.left || known.right);
    if (!ink.matches(image, lower, article, dy, allow_rounding) || (ink.rows && !ink.balanced())) return {};
    const Rect overlap{*left, top + dy, end, crop.bottom + 48 + dy};
    if (!distinct_moving_rows(image, lower, overlap, dy) &&
        !moving_article_sides(image, lower, *left, end, top, dy)) return {};
    ContextTravel result{*motion.dy, {*left, *right}, {}, {}};
    if (!extends) return result; // A revisit only updates the viewport and directory coverage.
    if (down) {
        result.extension = Image(w, dy);
        append_below_header(result.extension, 0, image, lower, crop, top, dy);
    } else {
        // Prepending makes the old shaded prefix visible in the incoming
        // frame. Replace it through the same bounded, undoable patch path
        // used by moving illustrations, preserving the new leading shadow.
        result.extension = image.crop({0, crop.top, w, crop.top + dy});
        result.illustration = {*left, dy, end, dy + top - crop.top};
        result.header.covered = top - crop.top;
    }
    return result;
}

// A title can pin after the first screen of an article. Its text need
// not reach the last row. Only extend a confirmed edge after checking
// the entire shared body below the unchanged strip.
std::optional<Match> late_header_match(const ContextRows& a, const ContextRows& b, const MotionEvidence* measured) {
    const int h = a.height(), w = a.width();
    if (a.bounds() != b.bounds() || w < 160 || h < 160 || h > ContextKeyCache::max_rows) return {};
    int top = stationary_toolbar(a, b, h / 4, false);
    if (!top) return {};
    const auto motion = measured ? *measured : measure_motion(a, b, a.bounds());
    if (!motion.dy || *motion.dy < -h * 2 / 3 || *motion.dy > h * 2 / 3 ||
        (!measured && *motion.dy < 0) || std::abs(*motion.dy) < 6 ||
        (!motion.spans_article && !(measured && motion.touches_selection))) return {};
    const int dy = std::abs(*motion.dy);
    const auto& upper = *motion.dy > 0 ? a : b;
    const auto& lower = *motion.dy > 0 ? b : a;
    // A one- or two-pixel underline can be translucent on a dark
    // background. Check it against the original unobscured article rows.
    int alpha = 0;
    for (int i = 0; i < 2 && top < h - dy; ++i) {
        const auto* current = lower.row(top);
        const auto* original = upper.row(top + dy);
        if (std::equal(current, current + w, original)) break;
        int unchanged = 0;
        const auto* other = upper.row(top);
        for (int x = 0; x < w; ++x) unchanged += current[x] == other[x];
        if (unchanged * 4 < w) {
            const int edge = std::max(8, w / 64);
            if (unchanged * 8 < w || !std::equal(current, current + edge, other) ||
                !std::equal(current + w - edge, current + w, other + w - edge)) return {};
        }
        int shade = rule_alpha(current, original, w);
        if (shade < 0) {
            shade = rule_alpha(current, original, w, true);
            if (shade < 0) return {};
            shade = -shade;
        }
        if (i && shade != alpha) return {};
        alpha = shade;
        ++top;
    }
    if (h - dy - top < h / 4) return {};
    for (int y = top; y < h - dy; ++y)
        if (!std::equal(upper.row(y + dy), upper.row(y + dy) + w, lower.row(y))) return {};
    return Match{*motion.dy, {}, {}, top, top};
}

// A bar can appear in the middle of a long step. Keep the view for
// one frame only. No pixels are committed until that entire prefix is
// confirmed stationary while a second movement advances the article.
std::optional<Match> new_header_above_selection(const ContextView& previous, const ContextRows& incoming,
                                               const MotionEvidence& motion) {
    const auto& a = previous.image;
    const auto crop = previous.selection;
    const int h = a.height(), w = a.width();
    if (incoming.bounds() != a.bounds() || w < 160 || h < 240 || h > ContextKeyCache::max_rows ||
        crop.top < 24 || crop.top > h / 4 || crop.height() < 48 || crop.bottom > h / 2) return {};
    if (!motion.dy || *motion.dy < crop.height() || *motion.dy > h - crop.bottom - 16 ||
        !motion.touches_selection || !motion.spans_article || !motion.spans_overlap) return {};
    int header = 0, rows = 0;
    for (int y = h - *motion.dy - 1; y >= 0; --y) {
        const auto* before = a.row(y + *motion.dy);
        if (std::equal(before, before + w, incoming.row(y))) continue;
        if (y >= crop.top - 16) return {};
        if (!header) header = y + 1;
        if (++rows >= 8) return Match{*motion.dy, {}, {}, header, header};
    }
    return {};
}

bool settled_new_header(const ContextRows& middle, const ContextRows& last, const MotionEvidence& motion,
                        int header, int available) {
    const auto settled = late_header_match(middle, last, &motion);
    if (!settled || settled->overlap_top < header || settled->overlap_top > available) return false;
    const int w = middle.width();
    for (int y = 0; y < header; ++y)
        if (!std::equal(middle.row(y), middle.row(y) + w, last.row(y))) return false;
    if (motion.spans_article) return true;
    // Text can end well before the right margin. Every pixel below the
    // toolbar has already agreed. Confirm both sides of the moving content
    // independently, excluding columns that stayed blank throughout.
    int left = w, right = 0;
    for (int y = settled->overlap_top; y < middle.height() - settled->displacement; ++y) {
        const auto* a = middle.row(y);
        const auto* b = last.row(y);
        for (int x = 0; x < left; ++x) if (a[x] != b[x]) { left = x; break; }
        for (int x = w - 1; x >= right; --x) if (a[x] != b[x]) { right = x + 1; break; }
    }
    return right - left > w / 2 &&
           moving_article_sides(middle, last, left, right, settled->overlap_top, settled->displacement);
}

// A banner outside a selected strip cannot establish the width of a
// sidebar. Omit its divider and any possible shadow for this probe only.
Margins label_search_insets(const ContextRows& a, const ContextRows& b, Rect selection) {
    const auto skip = [&](int available, bool bottom) {
        const int divider = outer_divider(a, b, available, bottom);
        return divider ? std::min(available, divider + max_shadow_rows) : 0;
    };
    return {skip(selection.top, false), skip(a.height() - selection.bottom, true)};
}

int outer_bar(const ContextRows& a, const ContextRows& b, const MotionEvidence& motion, PanelInsets panels,
              int available, bool bottom) {
    if (a.bounds() != b.bounds() || a.width() < 32 || available <= 0 || available >= a.height() ||
        panels.left < 0 || panels.right < 0 || panels.left >= a.width() || panels.right >= a.width()) return 0;
    const int divider = outer_divider(a, b, available, bottom);
    if (!motion.dy || !motion.spans_article || *motion.dy <= -a.height() || *motion.dy >= a.height()) return divider;
    if (!divider) return motion.spans_overlap ? stationary_toolbar(a, b, available, bottom) : 0;

    // A fixed rule may cast a short shadow onto moving text. Look only
    // outside the crop and only when the other view exposes the same
    // page rows. The gap will then use those original, unshaded pixels.
    const int h = a.height(), distance = std::abs(*motion.dy);
    const int width = a.width() - panels.left - panels.right;
    if (width * 2 <= a.width()) return divider;
    const bool shade_in_first = bottom == (*motion.dy > 0);
    const auto& shaded = shade_in_first ? a : b;
    const auto& clear = shade_in_first ? b : a;
    int previous = 128, levels = 0;
    const int end = std::min({available, divider + max_shadow_rows, h - 1 - distance});
    for (int i = divider; i <= end; ++i) {
        const auto* dark = shaded.row(bottom ? h - 1 - i : i) + panels.left;
        const auto* original = clear.row(bottom ? h - 1 - i - distance : i + distance) + panels.left;
        if (std::equal(dark, dark + width, original)) return levels >= 2 ? i : divider;
        const int alpha = rule_alpha(dark, original, width);
        if (alpha < 1 || alpha > previous) break;
        levels += alpha != previous;
        previous = alpha;
    }
    return divider;
}

namespace {
// The color of a translucent rule may change with the underlying page.
// Its two edges still have opposite contrast at the same rows in both
// frames. Use this only together with the separately verified shadow.
int translucent_rule(const ContextRows& a, const ContextRows& b, int available) {
    const int width = a.width(), limit = std::min(available, a.height() / 4);
    const auto brighter = [](uint32_t one, uint32_t other) {
        for (int bit : {0, 8, 16})
            if (((one >> bit) & 255u) < ((other >> bit) & 255u) + 2u) return false;
        return true;
    };
    const auto contrast = [&](int y, int x) {
        const auto p = a.row(y)[x], q = b.row(y)[x], u = a.row(y - 1)[x], v = b.row(y - 1)[x];
        if (brighter(p, u) && brighter(q, v)) return 1;
        return brighter(u, p) && brighter(v, q) ? -1 : 0;
    };
    for (int y = 1; y < limit; ++y) {
        const int sign = contrast(y, width / 2);
        if (!sign) continue;
        int samples = 0;
        for (int i = 0; i < 16; ++i) samples += contrast(y, (2 * i + 1) * width / 32) == sign;
        if (samples < 14) continue;
        int start = 0;
        for (int x = 0; x < width; ++x) start += contrast(y, x) == sign;
        if (start * 10 < width * 9) continue;
        for (int end = y + 1; end <= std::min(y + 4, limit); ++end) {
            int opposite = 0;
            for (int x = 0; x < width; ++x) opposite += contrast(end, x) == -sign;
            if (opposite * 3 >= width * 2) return end;
        }
    }
    return 0;
}
} // namespace

// A large jump may leave only a narrow text column beside a directory
// and a toolbar shadow in the overlap, outside both selected strips.
// Both ends of the actual text must independently confirm the jump.
std::optional<ContextTravel> past_shaded_bar(const ContextView& previous, const ContextRows& next,
                                             const MotionEvidence& motion, PanelInsets panels) {
    const auto& prior = previous.image;
    const auto crop = previous.selection;
    const int w = prior.width(), h = prior.height(), left = panels.left, right = w - panels.right;
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap || prior.bounds() != next.bounds() ||
        h > ContextKeyCache::max_rows || w < 192 || crop.height() < 96 || crop.left || crop.right != w ||
        intersect(prior.bounds(), crop) != crop || left < 0 || right > w || (left == 0) == (right == w) ||
        right - left <= w / 2 || *motion.dy <= -h || *motion.dy >= h) return {};
    const int dy = *motion.dy, step = std::abs(dy);
    if (step < crop.height() || (!motion.touches_selection && (step < crop.bottom || step + crop.top < h))) return {};
    const int divider = translucent_rule(prior, next, crop.top);
    const int top = divider + std::min(80, crop.height() / 3);
    if (!divider || top > crop.top || top + step < crop.top || h - top - step < std::max(96, h / 4)) return {};
    // Keep the entire directory stationary, even on rows outside both
    // selected strips. A changed link or a late footer invalidates the step.
    for (int y = divider; y < h; ++y) {
        const auto* a = prior.row(y);
        const auto* b = next.row(y);
        if (!std::equal(a, a + left, b) || !std::equal(a + right, a + w, b + right)) return {};
    }
    const auto& upper = dy > 0 ? prior : next;
    const auto& lower = dy > 0 ? next : prior;
    EdgeRounding ink;
    if (!shaded_prefix(upper, lower, {left, divider, right, top}, step, ink) ||
        !ink.matches(upper, lower, {left, top, right, h - step}, step, true) ||
        (ink.rows && !ink.balanced())) return {};

    // Only ignore columns that were entirely flat in both aligned views.
    int first = right, last = left;
    for (int y = top + 1; y < h - step; ++y) {
        const auto* a = upper.row(y + step);
        const auto* b = lower.row(y);
        const auto flat = [&](int x) {
            return a[x] == b[x] && a[x] == upper.row(top + step)[x] && b[x] == lower.row(top)[x];
        };
        int x = left;
        while (x < first && flat(x)) ++x;
        first = x;
        x = right;
        while (x > last && flat(x - 1)) --x;
        last = x;
    }
    if (last - first < std::max(w / 4, (right - left) / 3)) return {};
    // The end of the earlier view may fall inside the gap. Leave the
    // last 16 rows pixel-identical across both versions of that cut.
    const int cut = std::min(h, crop.top + step);
    if (cut - 16 < top + step) return {};
    for (int y = cut - 16; y < cut; ++y)
        if (!std::equal(upper.row(y) + left, upper.row(y) + right, lower.row(y - step) + left)) return {};
    const auto trim = [&](const ContextRows& image) {
        return ContextRows(image.source, {0, image.top + top, w, image.top + h});
    };
    const auto a = trim(prior), b = trim(next);
    const auto check = measure_motion(a, b, crop.offset(0, -top));
    if (check.dy != dy || !check.spans_article || !check.spans_overlap ||
        !moving_article_sides(a, b, first, last, 0, dy)) return {};
    // The shaded pixels in the lower frame are all before this cut.
    return ContextTravel{dy, panels, context_gap(prior, next, crop, dy, h), {}};
}

// A full-width bar outside a shallow selection can mask most of the
// apparent overlap. The untrimmed motion alone cannot authorize the jump.
// Both known directories must stay fixed, including their visible tails.
std::optional<ContextTravel> past_outer_bar(const ContextView& previous, const ContextRows& next,
                                            const MotionEvidence& motion, PanelInsets panels) {
    const auto& prior = previous.image;
    const auto crop = previous.selection;
    const int w = prior.width(), h = prior.height();
    if (!motion.dy || !motion.touches_selection || !motion.spans_article || motion.spans_overlap ||
        prior.bounds() != next.bounds() || h > ContextKeyCache::max_rows || crop.empty() ||
        intersect(prior.bounds(), crop) != crop || panels.left <= 0 || panels.right <= 0 ||
        panels.left + panels.right >= w / 2 || *motion.dy <= -h || *motion.dy >= h) return {};
    const int dy = *motion.dy, distance = std::abs(dy);
    if (distance < crop.height()) return {};
    const int top = outer_bar(prior, next, motion, panels, crop.top, false);
    const int end = h - outer_bar(prior, next, motion, panels, h - crop.bottom, true);
    if ((!top && end == h) || end - top - distance < std::max(96, crop.height() / 2)) return {};
    const int left = panels.left, right = w - panels.right;
    for (int y = top; y < end; ++y) {
        const auto* a = prior.row(y);
        const auto* b = next.row(y);
        if (!std::equal(a, a + left, b) || !std::equal(a + right, a + w, b + right)) return {};
    }
    const auto trim = [&](const ContextRows& image) {
        return ContextRows(image.source, {0, image.top + top, w, image.top + end});
    };
    const auto a = trim(prior), b = trim(next);
    const auto& upper = dy > 0 ? a : b;
    const auto& lower = dy > 0 ? b : a;
    for (int y = distance; y < a.height(); ++y) {
        const auto* row = upper.row(y);
        if (!std::equal(row + left, row + right, lower.row(y - distance) + left)) return {};
    }
    const auto check = measure_motion(a, b, crop.offset(0, -top));
    if (check.dy != motion.dy || !check.spans_overlap || !check.spans_article || !check.touches_selection ||
        !moving_article_sides(a, b, left, right, 0, dy)) return {};
    return ContextTravel{dy, panels, context_gap(prior, next, crop, dy, end), {}};
}

namespace {
// After a jump longer than half a page, some screen rows have no
// counterpart in the other frame. Only extend through plain, evenly
// spaced lines with the same paper and line spacing as the exact overlap.
bool continuous_lines(const ContextRows& upper, const ContextRows& lower, int step) {
    const int h = upper.height(), w = upper.width(), inset = w / 32;
    if (w < 96) return false;
    const auto paper = upper.row(step)[0];
    std::vector<unsigned char> lines(h + step);
    for (int y = 0; y < h + step; ++y) {
        const auto* row = y < h ? upper.row(y) : lower.row(y - step);
        if (row[0] != paper || row[w - 1] != paper) return false;
        const int blank = static_cast<int>(std::count(row + inset, row + w - inset, paper));
        if (blank < w / 3) return false;
        lines[y] = blank < w - 2 * inset;
    }
    // A stationary caption or button in the unshared area invalidates
    // the inferred extent even when it sits on a regular text line.
    for (int y = h - step; y < step; ++y) {
        const auto* a = upper.row(y);
        const auto* b = lower.row(y);
        int same = 0, ink = 0;
        for (int x = 0; x < w; ++x) {
            if (a[x] != b[x]) { same = ink = 0; continue; }
            ink += a[x] != paper;
            if (++same >= 16 && ink >= 3) return false;
        }
    }
    for (int pitch = 8; pitch <= std::min(96, (h - step) / 3); ++pitch) {
        const auto ink = std::count(lines.begin(), lines.begin() + pitch, 1);
        if (ink >= 3 && ink <= pitch - 2 && std::equal(lines.begin() + pitch, lines.end(), lines.begin())) return true;
    }
    return false;
}
} // namespace

// A short crop can skip entirely past its previous position. The full
// window can identify a title bar or composer cut by the alignment band,
// but only rows in that band may prove the step or fill a gap.
Rect article_between_bars(const ContextView& previous, const ContextRows& next, int dy, Rect covered, bool returning) {
    const auto& prior = previous.image;
    const auto crop = previous.selection;
    const int w = prior.width(), h = prior.height();
    if (!dy || w < 32 || prior.source_band() != next.source_band() ||
        prior.source.bounds() != next.source.bounds() || h > ContextKeyCache::max_rows || crop.height() < 48 ||
        intersect(prior.bounds(), crop) != crop || dy <= -h || dy >= h) return {};
    const int step = std::abs(dy);
    const int full = prior.source.height(), offset = prior.top;
    const int top = bordered_toolbar(prior.source, next.source, offset + crop.top, false, returning && dy > 0 ? step : 0);
    const int bottom = bordered_toolbar(prior.source, next.source, full - offset - crop.bottom, true,
                                        returning && dy < 0 ? step : 0);
    const int first = std::max(0, top - offset), end = std::min(h, full - bottom - offset);
    if ((!first && end == h) || end - first - step < std::max(96, (end - first) / 4)) return {};
    const bool start = (dy < 0) != returning;
    if (!covered.empty() && (start ? (!first || first >= covered.top) : (end == h || end <= covered.bottom))) return {};
    const Rect band{0, offset + first, w, offset + end};
    const ContextRows a(prior.source, band), b(next.source, band);
    const auto& upper = dy > 0 ? a : b;
    const auto& lower = dy > 0 ? b : a;
    for (int y = step; y < a.height(); ++y) {
        const auto* row = upper.row(y);
        if (!std::equal(row, row + w, lower.row(y - step))) return {};
    }
    const auto checked = measure_motion(a, b, crop.offset(0, -first));
    if (checked.dy != dy || !checked.spans_overlap || !checked.spans_article) return {};
    if (!covered.empty() && 2 * step > a.height() &&
        (!first || end == h || !continuous_lines(upper, lower, step))) return {};
    return {0, first, w, end};
}

// The active chapter can cover more than half of a short selection.
// Recover the paper from the stationary columns below that selection
// only after the header, both columns and the article agree.
std::optional<ContextTravel> highlighted_directories(const ContextView& previous, const ContextRows& incoming,
                                                      int dy, int fixed_top) {
    const auto& anchor = previous.image;
    const int h = anchor.height(), w = anchor.width(), step = std::abs(dy);
    const int top = previous.selection.top + fixed_top, last = previous.selection.bottom;
    if (fixed_top <= 0 || !step || step >= last - top || last - top < 48 || last > h ||
        previous.selection.left || previous.selection.right != w || previous.selection.top < 0 ||
        anchor.bounds() != incoming.bounds() || top < 8 || top > h / 4) return {};
    const Rect all{0, top, w, h};
    const auto left = fixed_directory(anchor, incoming, all, top, h, 0, false);
    const auto right = fixed_directory(anchor, incoming, all, top, h, 0, true);
    if (!left || !right || !*left || !*right) return {};
    const auto& upper = dy > 0 ? anchor : incoming;
    const auto& lower = dy > 0 ? incoming : anchor;
    const auto pinned = stopped_header_match(upper, lower, {*left, *right}, step, true);
    if (!pinned || pinned->overlap_top != top) return {};
    ContextTravel travel{dy, {*left, *right}, {}, {}};
    for (int side : {0, 1}) {
        const int x = side ? w - *right : 0;
        const int columns = side ? *right : *left;
        const Rect area{x, top, x + columns, h};
        const auto fill = panel_background(anchor.source, area.offset(0, anchor.top));
        if (fill.empty() || !std::equal(fill.begin() + 1, fill.end(), fill.begin())) return {};
        int blanks = 0, first = last, end = top;
        for (int y = top; y < last; ++y) {
            if (!std::equal(fill.begin(), fill.end(), anchor.row(y) + x)) continue;
            ++blanks;
            first = std::min(first, y);
            end = y;
        }
        if (blanks * 8 < last - top || (end - first) * 2 < last - top) return {};
        travel.background[side] = fill.front();
    }
    return travel;
}

// A short selection can start inside the sticky heading. If the
// captured header is already part of the fixed margins, the gap
// starts below it. If the header appeared later on, borrow the
// rows it obscures from the last verified view.
std::optional<ContextTravel> ScrollPanels::clipped_header(const ContextView& previous, const ContextRows& incoming,
                                                          int dy, int fixed_top, bool& disputed) const {
    const auto& anchor = previous.image;
    const auto crop = previous.selection;
    const auto& left = panels_[0];
    const auto& right = panels_[1];
    const int h = anchor.height(), w = anchor.width(), step = std::abs(dy);
    if (!left.anchor || !right.anchor || left.footer || right.footer || !step || fixed_top < 0 ||
        crop.left || crop.right != w || crop.top < 0 || crop.bottom > h ||
        anchor.bounds() != incoming.bounds() || step > h / 2 || (dy < 0 && !fixed_top)) return {};
    const int cut = fixed_top ? crop.top + fixed_top : left.anchor->confirmed_header;
    if (cut <= crop.top || cut + 48 > crop.bottom || cut + step > h ||
        (!fixed_top && cut != right.anchor->confirmed_header)) return {};
    const Rect body{0, cut, w, crop.bottom};
    const int first = previous.position + fixed_top;
    const int end = previous.position + crop.height();
    const PanelInsets columns{left.anchor->pixels.width(), w - right.anchor->x};
    const auto travel = [&](std::optional<int> head = {}) {
        ContextTravel result{dy, columns, context_gap(anchor, incoming, body, dy, h), {}};
        result.directory_heads = {head, head};
        return result;
    };

    // Past the heading, the entire selection (including its former
    // fixed portion) must translate with the document.
    if (left.document_top != right.document_top) return {};
    if (left.document_top && *left.document_top > first) {
        if (dy > 0) return {};
        if (crop.bottom + step > h) { disputed = true; return {}; }
        for (int y = crop.top; y < crop.bottom; ++y) {
            const auto* row = anchor.row(y);
            if (!std::equal(row, row + w, incoming.row(y + step))) {
                disputed = true;
                return {};
            }
        }
        return travel(*left.document_top);
    }
    for (const auto& side : panels_)
        if (side.first > first || side.end < end || side.keep_card_at_end) return {};

    const auto& upper = dy > 0 ? anchor : incoming;
    const auto& lower = dy > 0 ? incoming : anchor;
    auto pinned = stopped_header_match(upper, lower, columns, step, true);
    if (!pinned) {
        // A distant code sample or link may change independently.
        // Keep the divider, both crops and the adjoining overlap in
        // the check. Reconfirm motion in the full article as well.
        const int extent = std::max({h / 2, 4 * cut, crop.bottom + step + 48});
        const auto near = [extent](const ContextRows& image) {
            return ContextRows(image.source, {0, image.top, image.width(), image.top + extent});
        };
        if (extent < h && moving_article_sides(upper, lower, columns.left, w - columns.right, cut, step))
            pinned = stopped_header_match(near(upper), near(lower), columns, step, true);
    }
    if (pinned && pinned->overlap_top == cut) {
        if (fixed_top) return travel();
        ContextTravel result{dy, columns, {}, Image(w, dy)};
        append_below_header(result.extension, 0, anchor, incoming, crop, cut, dy);
        return result;
    }

    // Scrolling toward the page top can unpin the heading. Its
    // divider and both directories must retreat together, and the
    // wider article has to verify the larger step independently.
    if (dy > 0 || left.document_top) return {};
    const auto released = sticking_header_match(upper, lower, upper.bounds());
    if (!released || released->displacement != step || released->overlap_top != cut ||
        !released->panels[0] || !released->panels[1] ||
        released->panels[0]->first > columns.left || w - released->panels[1]->first > columns.right) {
        // A plain crop match would keep the old fixed bar even after
        // its full-width divider has disappeared. Wait for a clean
        // observation of the crossing before replacing the prefix.
        const auto* rule = anchor.row(cut - 1);
        const auto* now = incoming.row(cut - 1);
        const int usable = scrollbar_start(w);
        if (std::equal(rule + 1, rule + usable, rule))
            disputed = std::count(now, now + usable, rule[0]) < usable / 4;
        return {};
    }
    return travel(first - step + released->panels[0]->verified_travel);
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

} // namespace wsnip::scroll_detail
