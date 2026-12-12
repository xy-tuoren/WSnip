#include "core/scroll_motion.hpp"

#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
constexpr int max_shadow_rows = 16;

// A borderless bar can be present outside the crop. Only exclude a
// contiguous run of identical rows from the window edge, with actual
// lettering or icons spanning the bar. A blank margin is not a toolbar.
int stationary_toolbar(const ContextRows& a, const ContextRows& b, int available, bool bottom) {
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
    return marked >= 8 && right - left >= w / 8 ? still : 0;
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
        while (j > 0 && j > i - 4 && a.row(row(j))[w / 2] == color && b.row(row(j))[w / 2] == color) --j;
        const int outside = row(j);
        if (a.row(outside)[w / 2] == color || b.row(outside)[w / 2] == color) continue;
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

} // namespace wsnip::scroll_detail
