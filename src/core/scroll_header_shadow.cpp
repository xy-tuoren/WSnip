#include "core/scroll_motion.hpp"

#include <algorithm>
#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
int channel(uint32_t value, int bit) {
    return static_cast<int>((value >> bit) & 255u);
}

// Estimate the opacity of a neutral shadow against the original pixels
// at the measured page position. Check every channel, including text.
// A shadow can fade sooner at the two rounded corners of a toolbar.
int shadow_opacity(const uint32_t* clear, const uint32_t* shaded, int width) {
    const int rim = std::min(width / 20, 24);
    int64_t energy = 0, darkening = 0;
    int changed = 0;
    for (int x = rim; x < width - rim; ++x) {
        changed += clear[x] != shaded[x];
        for (int bit : {0, 8, 16}) {
            const int base = channel(clear[x], bit);
            energy += base * base;
            darkening += base * (base - channel(shaded[x], bit));
        }
    }
    if (!energy || darkening <= 0 || changed * 3 < width - rim * 2) return 0;
    const int alpha = std::max(1, static_cast<int>((255 * darkening + energy / 2) / energy));
    if (alpha > 40) return 0;
    for (int x = 0; x < width; ++x) {
        if ((clear[x] ^ shaded[x]) & 0xff000000u) return 0;
        for (int bit : {0, 8, 16}) {
            const int base = channel(clear[x], bit);
            const int drop = base - channel(shaded[x], bit);
            const int expected = (base * alpha + 127) / 255;
            const int minimum = x < rim || x >= width - rim ? 0 : expected;
            if (drop < minimum - 3 || drop > expected + 3) return 0;
        }
    }
    return alpha;
}

// Work backwards from clear text. The tint must grow towards the bar
// over several lines, allowing one level of rounding between neighbours.
int shadow_end(const ContextRows& upper, const ContextRows& lower, Rect area, int step) {
    int y = area.bottom;
    while (y > area.top) {
        const auto* clear = upper.row(y - 1 + step) + area.left;
        if (!std::equal(clear, clear + area.width(), lower.row(y - 1) + area.left)) break;
        --y;
    }
    const int first_clear = y;
    int peak = 0, levels = 0;
    while (y > area.top) {
        const int alpha = shadow_opacity(upper.row(y - 1 + step) + area.left, lower.row(y - 1) + area.left,
                                         area.width());
        if (!alpha || alpha + 1 < peak) break;
        if (alpha > peak) { peak = alpha; ++levels; }
        --y;
    }
    return peak >= 6 && levels >= 4 && first_clear - y >= 7 ? first_clear : 0;
}

// On dark paper the shadow can round almost to zero. Require a shared
// horizontal edge and multiple unchanged title strokes above the crop.
int title_edge(const ContextRows& a, const ContextRows& b, Rect area) {
    const int w = a.width();
    const auto falls = [](const ContextRows& rows, int y, int x) {
        const auto p = rows.row(y - 1)[x], q = rows.row(y)[x];
        for (int bit : {0, 8, 16}) if (channel(p, bit) < channel(q, bit) + 5) return false;
        return true;
    };
    int edge = 0;
    for (int y = area.top; y < area.bottom - 4; ++y) {
        const auto shared = [&](int x) { return falls(a, y, x) && falls(b, y, x); };
        int samples = 0;
        for (int i = 0; i < 24; ++i) samples += shared((2 * i + 1) * w / 48);
        if (samples < 12) continue;
        int count = 0;
        for (int x = 0; x < w; ++x) count += shared(x);
        if (count * 5 >= w * 3) { edge = y; break; }
    }
    if (!edge) return 0;
    int marks = 0;
    for (int y = area.top - 1; y >= std::max(0, area.top - 192); --y) {
        const auto* p = a.row(y);
        const auto* q = b.row(y);
        int ink = 0;
        for (int x = 1; x < w && ink < 8; ++x) {
            if (p[x] == p[x - 1] || p[x] != q[x] || p[x - 1] != q[x - 1]) continue;
            for (int bit : {0, 8, 16}) {
                if (std::abs(channel(p[x], bit) - channel(p[x - 1], bit)) < 24) continue;
                ++ink;
                break;
            }
        }
        if (ink >= 8 && ++marks == 12) return edge;
    }
    return 0;
}

int dark_shadow_end(const ContextRows& upper, const ContextRows& lower, Rect area, int step) {
    if (area.left || area.right != upper.width() || area.top < 32 || step < area.height()) return 0;
    const int edge = title_edge(upper, lower, area);
    if (!edge) return 0;
    int broad = 0, last = 0;
    for (int y = edge; y < area.bottom; ++y) {
        int changed = 0;
        for (int x = 0; x < area.width(); ++x) {
            const auto p = upper.row(y + step)[x], q = lower.row(y)[x];
            if (p == q) continue;
            if ((p ^ q) & 0xff000000u) return 0;
            for (int bit : {0, 8, 16})
                if (std::abs(channel(p, bit) - channel(q, bit)) > 16) return 0;
            ++changed;
        }
        broad += changed * 2 >= area.width();
        if (changed) last = y + 1;
    }
    return broad >= 4 && last + 8 <= area.bottom ? last : 0;
}

// Links inside a directory can change color or scroll independently.
// Require stationary strokes above and below every changed row.
bool anchored_menu(const ContextRows& a, const ContextRows& b, Rect area) {
    const auto same = [&](int y) {
        return std::equal(a.row(y) + area.left, a.row(y) + area.right, b.row(y) + area.left);
    };
    int first = area.top, end = area.bottom;
    while (first < end && same(first)) ++first;
    if (first == end) return true;
    while (end > first && same(end - 1)) --end;
    if ((end - first) * 3 > area.height() * 2) return false;
    const auto stationary = [&](int start, int stop) {
        int count = 0;
        for (int y = start + 1; y < stop; ++y) {
            const auto* row = a.row(y) + area.left;
            if (std::equal(row + 1, row + area.width(), row) ||
                std::equal(row, row + area.width(), a.row(y - 1) + area.left)) continue;
            if (++count >= 16) return true;
        }
        return false;
    };
    return stationary(area.top, first) && stationary(end, area.bottom);
}

// When a toolbar appears the menu below it can stick after travelling
// only part of the step. Find one continuous article through the middle.
// The retained, unplaced selection must then independently confirm
// that the menu stopped while the article kept moving.
PanelInsets moving_boundary(const ContextRows& upper, const ContextRows& lower, int top, int limit, int step) {
    const int width = upper.width();
    int left = 0, right = width;
    for (int y = top; y < limit - step; ++y) {
        const auto* a = upper.row(y + step);
        const auto* b = lower.row(y);
        for (int x = width / 2 - 1; x >= left; --x) if (a[x] != b[x]) { left = x + 1; break; }
        for (int x = width / 2; x < right; ++x) if (a[x] != b[x]) { right = x; break; }
        if ((left && right != width) || (right - left) * 5 < width * 3) return {};
    }
    return {left, width - right};
}

bool settled_menu(const Image& pending, const ContextRows& last, Rect crop, Rect menu, int clear, int step) {
    const ContextRows latest(last.source, crop.offset(0, last.top));
    const int left = menu.left ? 0 : menu.right, end = menu.left ? menu.left : crop.right;
    const auto shift = column_displacement(pending, latest, left, end, 0, 6);
    if (!shift || *shift <= 0 || *shift >= step || *shift + std::max(clear, crop.top) + 32 > crop.bottom) return false;
    for (int y = crop.top; y < crop.bottom; ++y) {
        const auto* row = pending.row(y - crop.top);
        if (!std::equal(row + menu.left, row + menu.right, last.row(y) + menu.left)) return false;
        if (y >= clear && y + *shift < crop.bottom) {
            const auto* moved = pending.row(y - crop.top + *shift);
            if (!std::equal(moved + left, moved + end, last.row(y) + left)) return false;
        }
    }
    return true;
}

// A browser may round the last pixel of several underlines differently
// after a menu sticks. Require unchanged paper and a solid, contrasting
// line at that edge in both views, including at a rounded corner.
bool rounded_label_edge(const ContextRows& upper, const ContextRows& lower, Rect area, Point p, int shift) {
    const auto a = upper.row(p.y + shift)[p.x], b = lower.row(p.y)[p.x];
    if ((a ^ b) & 0xff000000u) return false;
    for (int bit : {0, 8, 16})
        if (std::abs(channel(a, bit) - channel(b, bit)) > 16) return false;
    for (int sign : {-1, 1}) {
        if (!area.contains({p.x + 4 * sign, p.y}) || !area.contains({p.x - sign, p.y})) continue;
        for (int y = std::max(p.y - 1, area.top); y < std::min(p.y + 2, area.bottom); ++y) {
            const auto* old = upper.row(y + shift);
            const auto* now = lower.row(y);
            const auto paper = old[p.x - sign], stroke = old[p.x + sign];
            if (paper != now[p.x - sign]) continue;
            bool strong = false;
            for (int bit : {0, 8, 16}) strong |= std::abs(channel(stroke, bit) - channel(paper, bit)) >= 32;
            if (!strong) continue;
            bool same = true;
            for (int i = 1; i <= 4; ++i)
                same &= old[p.x + i * sign] == stroke && now[p.x + i * sign] == stroke;
            if (same) return true;
        }
    }
    return false;
}

// A single active-link highlight at the inner edge can change when
// the menu sticks. The remaining text and blank paper must be exact.
std::optional<uint32_t> sliding_menu(const ContextRows& upper, const ContextRows& lower, Rect visible, int shift) {
    const int width = visible.width();
    const int inner = visible.left ? visible.left : visible.right - width / 3;
    int differences = 0;
    bool only_edges = true;
    int first = visible.bottom, end = visible.top, marks = 0, blank = 0;
    std::optional<uint32_t> paper;
    for (int y = visible.top; y < visible.bottom; ++y) {
        const auto* a = upper.row(y + shift);
        const auto* b = lower.row(y);
        if (std::equal(a + visible.left, a + visible.right, b + visible.left)) {
            if (!std::equal(a + visible.left, a + visible.right, upper.row(y + shift - 1) + visible.left)) ++marks;
            if (std::equal(a + visible.left + 1, a + visible.right, a + visible.left)) {
                if (!paper) paper = a[visible.left];
                blank += a[visible.left] == *paper;
            }
        } else {
            first = std::min(first, y);
            end = y + 1;
            for (int x = visible.left; x < visible.right; ++x) {
                if (a[x] == b[x]) continue;
                if (x < inner || x >= inner + width / 3) return {};
                if (only_edges && (++differences > 48 || !rounded_label_edge(upper, lower, visible, {x, y}, shift)))
                    only_edges = false;
            }
        }
    }
    if ((!only_edges && (end - first) * 2 > visible.height()) || marks < 12 || blank < 8) return {};
    return paper;
}

// Coordinates are local to the capture's alignment band. The two images
// are ordered by page position, including when scrolling upwards.
struct ArticleBand {
    const ContextRows& upper;
    const ContextRows& lower;
    Rect crop;
    int top, limit, step;

    ContextRows clipped(const ContextRows& rows) const {
        return {rows.source, {0, rows.top + top, rows.width(), rows.top + limit}};
    }

    // Above a centered crop, extend the search for fixed strokes up to
    // the first tinted row. The middle fifth excludes both possible menus.
    int directory_top() const {
        int first = top;
        const int inset = upper.width() * 2 / 5;
        while (top < crop.top && first > 0) {
            const auto* line = upper.row(first - 1 + step);
            if (!std::equal(line + inset, line + upper.width() - inset, lower.row(first - 1) + inset)) break;
            --first;
        }
        return first;
    }

    std::optional<int> directory(int first, bool right, PanelColors& paper) const {
        const auto width = fixed_directory(upper, lower, crop, first, limit, 0, right, {.trim_blank = true});
        if (width) return width;
        // The title can cover the blank lines normally used to sample
        // the fill. Look for exposed paper farther down the same menu.
        const auto sample = crop.offset(0, limit - crop.bottom);
        return fixed_directory(upper, lower, sample, first, limit, 0, right,
                               {.background = &paper[right ? 1 : 0], .trim_blank = true, .clipped_by_banner = true});
    }

    bool confirms_article(int left, int right, int clear) const {
        int selected = 0;
        for (int y = clear; y < limit - step; ++y) {
            const auto* row = lower.row(y);
            if (!std::equal(row + left, row + right, upper.row(y + step) + left)) return false;
            if (y >= crop.top && y < crop.bottom && !std::equal(row + left, row + right, upper.row(y) + left)) ++selected;
        }
        const Rect overlap{left, top + step, right, limit};
        return selected >= 4 && distinct_moving_rows(upper, lower, overlap, step) &&
               moving_article_sides(clipped(upper), clipped(lower), left, right, 0, step, 8);
    }

    bool follow_directory(ContextTravel& travel, int position, int clear, bool known, const Image* pending) const {
        const int width = crop.width();
        const bool right = travel.panels.right > 0;
        const int left = right ? width - travel.panels.right : 0;
        const int end = right ? width : travel.panels.left;
        const Rect menu{left, crop.top, end, limit};
        if (pending) {
            if (!settled_menu(*pending, lower, crop, menu, clear, step)) return false;
        } else if (anchored_menu(upper, lower, menu)) return true;
        else if (!known) return false;

        const auto delta = column_displacement(clipped(upper), clipped(lower), left, end, 0);
        if (!delta || *delta <= 0 || *delta > step) return false;
        const int shift = *delta;
        if (pending || travel.dy < 0) {
            const Rect visible{left, std::max(clear, crop.top), end, crop.bottom};
            if (shift >= step || shift > visible.height() || crop.bottom + shift > limit) return false;
            const auto paper = sliding_menu(upper, lower, visible, shift);
            if (!paper) return false;
            if (pending) {
                travel.background[right ? 1 : 0] = paper;
                travel.header = {clear, shift, std::max(0, clear - crop.top), shift};
            } else {
                // Scrolling back above the point where the menu stuck.
                // The prepended strip must include its whole original
                // copy, including the newly visible rows below the crop.
                if (step < shift + crop.height()) return false;
                const int head = position - step + shift;
                travel.directory_heads[right ? 1 : 0] = head;
                travel.directory_start = head + crop.height();
            }
            return true;
        }
        // At the bottom the directory may be leaving the screen with
        // the article. Suppress only the rows already represented.
        if (shift < step && step > crop.bottom - std::max(crop.top, top)) return false;
        for (int y = top; y < limit - shift; ++y) {
            const auto* row = upper.row(y + shift);
            if (!std::equal(row + left, row + end, lower.row(y) + left)) return false;
        }
        if (shift == step) travel.panels = {};
        else travel.directory_end = position + step + crop.height() - shift;
        return true;
    }
};
} // namespace

std::optional<ContextTravel> shadowed_window_travel(const ContextView& previous, const ContextRows& next, int dy,
                                                     PanelInsets known, bool extends, const Image* pending) {
    const auto& prior = previous.image;
    const int w = prior.width(), h = prior.height();
    const auto crop = previous.selection;
    if (next.bounds() != prior.bounds() || w < 192 || h > ContextKeyCache::max_rows || dy <= -h || dy >= h ||
        crop.left || crop.right != w || crop.height() < 96 || crop.top <= 0 || crop.bottom > h * 3 / 4 ||
        (known.left && known.right)) return {};
    // A large step can leave only the start of a centered crop in the
    // overlap. Verify the moving article above it, all the way up to the
    // shadow, and keep at least 48 shared rows from the selection.
    const bool central = crop.top >= h / 4;
    const int required = (central ? crop.top : crop.bottom) + 48;
    const int step = std::abs(dy), top = central ? h / 4 : crop.top + crop.height() / 4;
    if (step < 16 || step > h - required || top > h / 4) return {};
    // A separate footer cannot supply article pixels. Strip only full
    // rows that are identical at the same position on screen.
    int limit = h;
    while (limit > crop.bottom && std::equal(prior.row(limit - 1), prior.row(limit - 1) + w,
                                              next.row(limit - 1))) --limit;
    if (limit - step < required) return {};

    const auto& upper = dy > 0 ? prior : next;
    const auto& lower = dy > 0 ? next : prior;
    const ArticleBand band{upper, lower, crop, top, limit, step};
    const bool established = known.left || known.right;
    ContextTravel result{dy, known, {}, {}};
    if (!established && pending && dy > 0 && pending->width() == w && pending->height() == crop.height())
        result.panels = moving_boundary(upper, lower, top, limit, step);
    const bool arriving = !established && (result.panels.left || result.panels.right);
    if (!established && !arriving) {
        const int first = band.directory_top();
        const auto left = band.directory(first, false, result.background);
        const auto right = band.directory(first, true, result.background);
        if (!left || !right || (*left && *right)) return {};
        result.panels = {*left, *right};
    }
    const int side = result.panels.left + result.panels.right;
    if (side && (side < w / 12 || side > w * 2 / 5)) return {};
    const Rect rim{result.panels.left, central ? 0 : crop.top, w - result.panels.right, top};
    int clear = shadow_end(upper, lower, rim, step);
    if (!clear) clear = dark_shadow_end(upper, lower, rim, step);
    if (!clear || !band.confirms_article(rim.left, rim.right, clear)) return {};
    if (side && !band.follow_directory(result, previous.position, clear, established, arriving ? pending : nullptr))
        return {};
    if (!extends) return result;
    if (dy > 0) {
        result.visible_suffix = established && !result.header.travel && step <= crop.bottom - std::max(clear, crop.top);
        result.extension = Image(w, step);
        append_below_header(result.extension, 0, upper, lower, crop, clear, step);
    } else {
        // Keep one leading header. The new frame also provides a clean
        // replacement for the shadow at the old top of the canvas.
        result.extension = upper.crop({0, crop.top, w, crop.top + step});
        if (clear > crop.top) {
            result.illustration = {rim.left, step, rim.right, step + clear - crop.top};
            result.header.covered = clear - crop.top;
        }
    }
    return result;
}

} // namespace wsnip::scroll_detail
