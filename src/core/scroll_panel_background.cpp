#include "core/scroll_panels.hpp"
#include "core/scroll_motion.hpp"

#include <algorithm>
#include <cstdlib>

namespace wsnip::scroll_detail {
namespace {
uint64_t column_signature(const Image& frame, Rect area) {
    uint64_t key = 14695981039346656037ull;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = frame.row(y);
        for (int x = area.left; x < area.right; ++x) key = (key ^ row[x]) * 1099511628211ull;
    }
    return key;
}

bool same_color(uint32_t a, uint32_t b) {
    if (a == b) return true;
    if ((a ^ b) & 0xff000000u) return false;
    for (int shift : {0, 8, 16}) {
        const int delta = int((a >> shift) & 255u) - int((b >> shift) & 255u);
        if (std::abs(delta) > 1) return false;
    }
    return true;
}

// The new part must stay in screen coordinates. A fixed title above a
// scrolling list is insufficient, even if most of the column is blank.
bool stationary_columns(const Image& a, const Image& b, Rect area, int step) {
    int witnesses = 0, first = area.bottom, last = area.top;
    const int trim = std::min(area.height() / 6, 96);
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* before = a.row(y);
        const auto* now = b.row(y);
        const bool inside = y >= area.top + trim && y + step >= area.top && y + step < area.bottom;
        const auto* moved = inside ? a.row(y + step) : nullptr;
        int stationary = 0;
        for (int x = area.left; x < area.right; ++x) {
            if (!same_color(before[x], now[x])) return false;
            if (moved && !same_color(moved[x], now[x])) ++stationary;
        }
        if (stationary >= std::max(4, area.width() / 16)) {
            ++witnesses;
            first = std::min(first, y);
            last = y;
        }
    }
    return witnesses >= 8 && last - first >= area.height() / 8;
}

// Use a background visible across the complete added strip. The earlier
// sidebar keeps its original colors and its earlier anchor.
std::optional<uint32_t> common_paper(const Image& image, Rect area) {
    uint32_t paper = 0;
    int balance = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = image.row(y);
        if (!std::equal(row + area.left, row + area.right - 1, row + area.left + 1)) continue;
        if (!balance) paper = row[area.left];
        balance += paper == row[area.left] ? 1 : -1;
    }
    if (!balance) return {};
    int first = area.bottom, last = area.top, lines = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = image.row(y);
        if (!std::all_of(row + area.left, row + area.right, [paper](uint32_t p) { return p == paper; })) continue;
        first = std::min(first, y);
        last = y;
        ++lines;
    }
    if (lines * 4 < area.height() || (last - first) * 2 < area.height()) return {};
    return paper;
}

// A picture may fill most of a short crop. Look for the surrounding
// paper in the same menu above and below the selection. Require both
// borders to stay clear, and a visible gap outside the cropped rows.
std::optional<uint32_t> menu_paper(const ContextRows& frame, Rect crop, int x, int end) {
    const int h = frame.height();
    if (x < 0 || end > frame.width() || end - x < 16 || crop.height() < 64 ||
        crop.top < h / 4 || crop.bottom > h - h / 4) return {};
    const Rect area{x, crop.top / 4, end, h - (h - crop.bottom) / 4};
    const auto color = common_paper(frame.source, area.offset(0, frame.top));
    if (!color) return {};
    int longest = 0, run = 0, marked = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* row = frame.row(y);
        if (row[x] != *color || row[end - 1] != *color) return {};
        const bool blank = std::all_of(row + x, row + end, [&](uint32_t p) { return p == *color; });
        if (!blank) ++marked;
        if (blank && (y < crop.top || y >= crop.bottom)) longest = std::max(longest, ++run);
        else run = 0;
    }
    if (longest < crop.height() / 4 || marked < 12) return {};
    return color;
}

// A button can extend a little past the fixed toolbar into the new
// column. Its opaque pixels must still be in the first viewport and its
// antialiased rim can only combine those colors with earlier text.
struct MenuButton {
    int reproduced{}, blended{};
    Rect bounds{};

    bool accept(const uint32_t* first, const uint32_t* now, uint32_t old, uint32_t paper,
                int border, int x, int y) {
        if (same_color(first[border], paper) || !same_color(first[border], now[border]) ||
            ((first[x] ^ now[x]) & 0xff000000u) || ((old ^ now[x]) & 0xff000000u)) return false;
        for (int i = x; i != border; i += x < border ? 1 : -1)
            if (same_color(first[i], paper)) return false;
        bounds = unite(bounds, {x, y, x + 1, y + 1});
        if (same_color(first[x], now[x])) { ++reproduced; return true; }
        for (int bit : {0, 8, 16}) {
            const auto channel = [bit](uint32_t p) { return static_cast<int>((p >> bit) & 255u); };
            const int lo = std::min(channel(old), channel(first[x]));
            const int hi = std::max(channel(old), channel(first[x]));
            if (channel(now[x]) < lo - 5 || channel(now[x]) > hi + 5) return false;
        }
        ++blended;
        return true;
    }
    bool verified(int height) const {
        return bounds.empty() || (bounds.height() >= 8 && bounds.height() <= height / 4 &&
                                  reproduced >= std::max(16, blended * 8));
    }
};

// A column may settle after sliding a few pixels opposite the document.
// In that case the last strip already holds a second copy of its links.
// Recover only one strip, and only if every new row has an older source.
int repeated_menu_tail(const std::map<int, Image>& strips, const Image& menu, Rect area,
                       int edge, bool right, uint32_t paper) {
    const int h = menu.height(), w = menu.width();
    if (h > ContextKeyCache::max_rows || area.top || area.bottom != h || area.width() < 48 ||
        area.left < 1 || area.right >= w || strips.empty() || strips.begin()->first != 0) return 0;
    const auto& first = strips.begin()->second;
    auto recent = strips.lower_bound(edge);
    if (recent == strips.begin() || first.height() != h || first.width() != w) return 0;
    --recent;
    const int added = edge - recent->first;
    if (added < std::max(32, h / 20) || added > h / 3 || added != recent->second.height() ||
        recent->second.width() != w || recent->first < h) return 0;
    const int start = h - added;
    const int limit = std::min(h / 10, added / 2);
    const int origin = recent->first - h;
    const auto earlier = [&](int y) -> const uint32_t* {
        const int row = origin + y;
        const auto it = std::prev(strips.upper_bound(row));
        return it->second.width() == w && row - it->first < it->second.height()
            ? it->second.row(row - it->first) : nullptr;
    };
    const int fringe = std::min(24, area.width() / 12);
    const int left = area.left + (right ? 0 : fringe), end = area.right - (right ? fringe : 0);
    const auto has_ink = [&](const uint32_t* row) {
        int count = 0;
        for (int x = left; x < end; ++x)
            if (!same_color(row[x], paper) && ++count >= 4) return true;
        return false;
    };
    // Match the onset of a separate group of links below a blank gap.
    int before = -1, after = -1;
    for (int y = start - limit; y < h; ++y) {
        const auto* old = earlier(y);
        if (!old) return 0;
        if (before < 0 && has_ink(old)) before = y;
        if (after < 0 && has_ink(menu.row(y))) after = y;
        if (before >= 0 && after >= 0) break;
    }
    const int shift = after - before;
    if (before < start - limit + 4 || after < start + 4 || shift <= 0 || shift > limit) return 0;

    int heading = 0, links = 0;
    MenuButton button;
    for (int y = h / 3; y < h; ++y) {
        const auto* old = earlier(y - shift);
        const auto* now = menu.row(y);
        if (!old) return 0;
        if (y >= start) {
            if (!std::equal(now + area.left, now + area.right, recent->second.row(y - start) + area.left)) return 0;
            links += has_ink(now);
        } else if (has_ink(now)) {
            const auto* aligned = earlier(y + added);
            if (!aligned) return 0;
            int different = 0;
            for (int x = left; x < end; ++x) different += !same_color(aligned[x], now[x]);
            heading += different >= 4;
        }
        for (int x = area.left; x < area.right; ++x) {
            if (same_color(old[x], now[x])) continue;
            if (x >= left && x < end) return 0;
            const int border = right ? area.right : area.left - 1;
            if (!button.accept(first.row(y), now, old[x], paper, border, x, y)) return 0;
        }
    }
    return heading >= 12 && links >= 12 && button.verified(h) ? added : 0;
}

constexpr int minimum_stroke_rows = 16;

// A thin antialiased stem can cover exactly half a short crop. At a
// zero vote the cancellation pass can end on an arbitrary glyph color.
// Accept only a unique mode flanked by the same background on both sides.
std::optional<uint32_t> stroke_background(const Image& image, Rect area, int x,
                                          std::span<const uint32_t> fill, std::span<const int> votes) {
    int left = x - 1, right = x + 1;
    if (left >= 0 && !votes[left]) --left;
    if (right < area.width() && !votes[right]) ++right;
    if (left < 0 || right >= area.width() || right - left > 3 ||
        votes[left] <= 0 || votes[right] <= 0 || fill[left] != fill[right]) return {};

    const auto paper = fill[left];
    int matching = 0;
    uint32_t ink = paper;
    bool mixed = false;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto pixel = image.row(y)[area.left + x];
        if (pixel == paper) ++matching;
        else if (ink == paper) ink = pixel;
        else if (ink != pixel) mixed = true;
    }
    if (!mixed || matching * 2 != area.height()) return {};
    return paper;
}
} // namespace

// The overlay detector stops at the menu boundary. If a button straddles
// that boundary, removing just its inner half would leave a clipped icon.
// Keep the whole original in the strip aligned to the retained menu only.
bool ScrollPanels::retains_button(const Image& previous, const Image& current, int strip_top, Rect body, Rect area) const {
    const bool right = area.right == body.right;
    if (!right && area.left != body.left) return false;
    const auto& panel = panels_[right];
    const auto& candidate = pending_[right];
    const int boundary = right ? body.right : body.left;
    if (panel.anchor) {
        const auto& menu = *panel.anchor;
        if (panel.document_top.value_or(menu.top) != strip_top ||
            boundary != (right ? menu.x : menu.pixels.width())) return false;
    } else if (!candidate || candidate->gap.tentative || candidate->anchor_top != strip_top ||
               boundary != (right ? candidate->gap.last : candidate->gap.first)) return false;

    constexpr int reach = 4;
    if (area.height() < 16 || boundary < reach || boundary + reach > current.width()) return false;
    const int edge = right ? boundary : boundary - 1;
    // A later detection may end exactly at the last antialiased pixel.
    // Sample immediately outside the half-open box when possible.
    const int above = std::max(body.top, area.top - 1);
    const int below = std::min(body.bottom - 1, area.bottom);
    const auto paper = previous.row(above)[edge];
    if (!same_color(paper, current.row(above)[edge]) ||
        !same_color(paper, previous.row(below)[edge]) ||
        !same_color(paper, current.row(below)[edge])) return false;
    int run = 0;
    for (int y = area.top + 1; y < area.bottom - 1; ++y) {
        const auto* a = previous.row(y);
        const auto* b = current.row(y);
        const auto color = a[edge];
        int contrast = 0;
        for (int shift : {0, 8, 16})
            contrast += std::abs(int((color >> shift) & 255u) - int((paper >> shift) & 255u));
        bool spans = contrast >= 48;
        for (int x = boundary - reach; spans && x < boundary + reach; ++x)
            spans = same_color(a[x], color) && same_color(b[x], color);
        if (!spans) run = 0;
        else if (++run >= 8) return true;
    }
    return false;
}

void ScrollPanels::extend_side(Panel& panel, const Image& previous, const Image& current, Margins fixed,
                               const std::optional<PanelGap>& gap, int previous_position, int position,
                               Rect old_body, Rect body, const std::map<int, Image>& strips) {
    const auto& anchor = *panel.anchor;
    const int step = position - previous_position;
    const int bottom = current.height() - fixed.bottom;
    const bool down = step > 0;
    const int edge = down ? old_body.bottom : old_body.top;
    if (!step || previous_position + (down ? bottom : fixed.top) != edge ||
        bottom - fixed.top < 96 || panel.footer || panel.keep_card_at_end) return;
    auto& extra = panel.extra;
    const bool right = anchor.x > 0;
    Rect area = extra.area;
    if (extra.fill) {
        if ((down ? area.bottom : area.top) != edge) return;
    } else {
        if (!gap || gap->tentative || std::abs(step) < 2) return;
        const int x = right ? anchor.x : anchor.pixels.width();
        area.left = right ? gap->last : x;
        area.right = right ? x : gap->first;
        if (area.width() < std::max(8, current.width() / 40)) return;
    }
    area.top = fixed.top;
    area.bottom = bottom;
    if (intersect(current.bounds(), area) != area) return;
    // After undo the previous viewport may combine several scroll
    // positions. Only resume a locked column on an exact recurrence.
    if (!stationary_columns(previous, current, area, step) &&
        (!extra.fill || extra.step || extra.signature != column_signature(current, area))) {
        if (extra.step) extra = {};
        return;
    }
    if (!extra.fill) {
        const auto paper = common_paper(current, area);
        if (!paper) return;
        auto fill = std::make_shared<const std::vector<uint32_t>>(area.width(), *paper);
        extra = {{area.left, edge, area.right, edge}, step, std::move(fill), column_signature(current, area)};
        if (down && !anchor.top && !old_body.top)
            extra.area.top -= repeated_menu_tail(strips, previous, area, edge, right, *paper);
    } else if (extra.step && extra.step != step) extra.step = 0;
    if (down) extra.area.bottom = body.bottom;
    else extra.area.top = body.top;
}

std::vector<uint32_t> panel_background(const Image& image, Rect area) {
    std::vector<uint32_t> colors(area.width());
    std::vector<int> votes(area.width());
    for (int y = area.top; y < area.bottom; ++y) {
        const auto row = image.row(y) + area.left;
        for (int x = 0; x < area.width(); ++x) {
            if (votes[x] == 0) { colors[x] = row[x]; votes[x] = 1; }
            else votes[x] += row[x] == colors[x] ? 1 : -1;
        }
    }
    if (area.height() >= minimum_stroke_rows && area.height() % 2 == 0) {
        for (int x = 0; x < area.width(); ++x) {
            if (votes[x]) continue;
            if (auto paper = stroke_background(image, area, x, colors, votes)) colors[x] = *paper;
        }
    }
    return colors;
}

bool visible_panel_background(const Image& image, Rect area, std::span<const uint32_t> fill) {
    // Staggered or wrapped labels can ink most scanlines, even though each
    // column has a clear background. Also require whole matching rows across
    // the selection so a synthetic combination of colors cannot pass.
    if (area.empty() || area.width() != static_cast<int>(fill.size())) return false;
    std::vector<int> votes(area.width(), area.height());
    int first = area.bottom, last = area.top, clear = 0;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto row = image.row(y) + area.left;
        if (std::equal(fill.begin(), fill.end(), row)) {
            first = std::min(y, first); last = y; ++clear;
        } else {
            for (int x = 0; x < area.width(); ++x) votes[x] -= 2 * (row[x] != fill[x]);
        }
    }
    if (clear * 4 < area.height() || (last - first) * 2 < area.height()) return false;
    for (int x = 0; x < area.width(); ++x) {
        if (votes[x] > 0) continue;
        if (votes[x] < 0 || area.height() < minimum_stroke_rows ||
            stroke_background(image, area, x, fill, votes) != fill[x]) return false;
    }
    return true;
}

std::optional<uint32_t> ScrollPanels::BoundaryRows::exposed_paper(int x, int columns) const {
    if (!prior || !next || prior->image.bounds() != next->source.bounds() || x < 0 ||
        columns < 16 || x > next->width() - columns) return {};
    const auto before = prior->view(next->source_band());
    if (before.selection.height() != prior->selection.height()) return {};
    for (int y = 0; y < next->height(); ++y) {
        const auto* row = before.image.row(y) + x;
        if (!std::equal(row, row + columns, next->row(y) + x)) return {};
    }
    return menu_paper(before.image, before.selection, x, x + columns);
}

// When the article is narrower than the two menus together, a small
// moving region alone could be a video. Check both entire menus, the
// complete article overlap, and independent motion in both text columns.
std::optional<ContextTravel> ScrollPanels::between_directories(const ContextView& previous, const ContextRows& current,
                                                               const MotionEvidence& motion, PanelInsets known) const {
    const auto& base = previous.image;
    const auto crop = previous.selection;
    const int w = base.width(), h = base.height();
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap || !motion.touches_selection ||
        w < 256 || h < 240 || h > ContextKeyCache::max_rows || base.bounds() != current.bounds() ||
        crop.left || crop.right != w || crop.height() < 64 || crop.top < h / 4 || crop.bottom > h - h / 4) return {};
    const int dy = *motion.dy;
    if (!dy || dy < -h / 2 || dy > h / 2) return {};
    const auto side = [&](int saved, bool right) {
        const int limit = saved ? saved : w * 2 / 5;
        if (limit < w / 8 || limit > w * 2 / 5) return 0;
        const int width = stationary_width(base, current, 0, h, limit, right);
        return saved && width != saved ? 0 : width;
    };
    const int left = side(known.left, false), right = side(known.right, true);
    if (left < w / 8 || right < w / 8 || (w - left - right) * 3 < w) return {};
    const auto still = [&](int y) {
        return std::equal(base.row(y) + left, base.row(y) + w - right, current.row(y) + left);
    };
    const int distance = std::abs(dy);
    int top = 0, bottom = h;
    while (top < h && still(top)) ++top;
    while (bottom > top && still(bottom - 1)) --bottom;
    if (top > h / 8 || h - bottom > h / 8 || bottom - top - distance < h / 3) return {};
    const auto& upper = dy > 0 ? base : current;
    const auto& lower = dy > 0 ? current : base;
    for (int y = top + distance; y < bottom; ++y) {
        const auto* row = upper.row(y);
        if (!std::equal(row + left, row + w - right, lower.row(y - distance) + left)) return {};
    }
    const auto paper = menu_paper(base, crop, 0, left);
    if (!paper || menu_paper(base, crop, w - right, w) != paper) return {};
    for (const auto& panel : panels_) {
        if (!panel.anchor) continue;
        const auto& fill = panel.anchor->fill;
        if (panel.first > previous.position || panel.end < previous.position + crop.height() ||
            panel.footer || panel.extra.step || panel.extra.fill || !panel.backdrop.empty() ||
            !std::all_of(fill.begin(), fill.end(), [&](uint32_t pixel) { return pixel == *paper; })) return {};
    }
    if (!moving_article_sides(upper, lower, left, w - right, top, distance)) return {};
    ContextTravel result{dy, {left, right}, context_gap(base, current, crop, dy, bottom), {}};
    result.background = {paper, paper};
    return result;
}

// The selected article has a known side directory. The last step also
// identified where the article stopped at a pane outside the selection.
// Clip only when every pixel beyond that boundary still agrees.
static Rect fixed_pane_body(const ContextView& view, const ContextRows& next, PanelInsets sides) {
    const auto& prior = view.image;
    const auto crop = view.selection;
    const auto body = view.edge_body;
    if ((!sides.left && !sides.right) || next.bounds() != prior.bounds() ||
        body.left != sides.left || body.right != prior.width() - sides.right ||
        intersect(body, view.moving_rows) != body || intersect(body, prior.bounds()) != body ||
        body.top > crop.top || body.bottom < crop.bottom ||
        body.height() < crop.height() + 96 || prior.height() - body.height() < 16) return {};
    const auto fixed = [&](int start, int end) {
        if (start == end) return true;
        const auto* first = prior.row(start);
        return std::equal(first, first + static_cast<size_t>(end - start) * prior.width(), next.row(start));
    };
    if (!fixed(0, body.top) || !fixed(body.bottom, prior.height())) return {};
    return {0, body.top, prior.width(), body.bottom};
}

std::optional<ContextTravel> ScrollPanels::beside_fixed_pane(const ContextSample& previous, const ContextRows& incoming,
                                                             PanelInsets sides) const {
    const auto reference = previous.view(incoming.source_band());
    const auto pane = fixed_pane_body(reference, incoming, sides);
    if (pane.empty()) return {};
    const auto area = pane.offset(0, incoming.top);
    const auto local = previous.view(area);
    const ContextRows next(incoming.source, area);
    if (auto travel = context_travel(local, next, sides, false)) return travel;

    // The incoming text may also enter the old directory gutter. Apply
    // the same width check used when committing the original capture.
    const auto motion = measure_motion(local.image, next, local.selection);
    if (!motion.dy || !motion.spans_article || !motion.spans_overlap) return {};
    const auto revised = wider_article(reference, incoming, *motion.dy);
    return measured_travel(local, next, motion, revised.value_or(sides), {});
}

// A directory measured in a short selection can include the empty
// gutter beside the first paragraph. If later lines actually enter that
// gutter, expose their pixels already stored in the unmodified strips.
std::optional<PanelInsets> ScrollPanels::wider_article(const ContextView& prior, const ContextRows& current, int dy) const {
    const auto& previous = prior.image;
    const auto crop = prior.selection;
    const auto origin = prior.position;
    const int width = previous.width(), h = previous.height(), step = std::abs(dy);
    if (step < 4 || current.bounds() != previous.bounds() || step > crop.height() ||
        crop.height() < 48 || h <= crop.height() || crop.left || crop.right != width ||
        intersect(crop, current.bounds()) != crop) return {};
    int top = std::min(crop.top, h / 4), bottom = std::max(crop.bottom, h - h / 4);
    auto proposed = insets(width, origin, origin + crop.height());
    const auto pane = prior.edge_body.top > top || prior.edge_body.bottom < bottom
        ? fixed_pane_body(prior, current, proposed) : Rect{};
    if (!pane.empty()) {
        top = std::max(top, pane.top);
        bottom = std::min(bottom, pane.bottom);
    }
    if (bottom - top - step < 64) return {};
    bool revised = false;
    const auto& upper = dy > 0 ? previous : current;
    const auto& lower = dy > 0 ? current : previous;
    for (int side : {0, 1}) {
        const auto& panel = panels_[side];
        if (!panel.anchor || panel.first > origin || panel.end < origin + crop.height() || panel.footer ||
            panel.document_top || panel.keep_card_at_end) continue;
        const auto& old = *panel.anchor;
        const int size = old.pixels.width();
        if (size < 20 || size > width / 2 || old.x != (side ? width - size : 0) ||
            old.pixels.height() != crop.height() || static_cast<int>(old.fill.size()) != size ||
            (panel.head_pixels && panel.head_pixels->bounds() != old.pixels.bounds())) continue;
        const int inside = side ? old.x : old.x + size - 1;
        const int sign = side ? 1 : -1;
        const auto paper = old.fill[side ? 0 : size - 1];
        const auto moved = [&](int x) {
            int up = 0, down = 0, ink = 0;
            for (int y = top + step; y < bottom; ++y) {
                const auto value = upper.row(y)[x];
                if (value != lower.row(y - step)[x]) return -1;
                ink += value != paper;
                up += value != lower.row(y)[x];
                down += value != upper.row(y - step)[x];
            }
            if (!ink && !up && !down) return 0;
            const int evidence = std::min({up, down, ink});
            return evidence >= 4 ? evidence : -1;
        };
        if (moved(inside) < 4 || moved(inside - sign) < 4) continue;
        int reveal = 0, clear = 0;
        for (int i = 0; i < std::min(width / 16, size - 16); ++i) {
            const int x = inside + sign * i;
            const int local = x - old.x;
            if (old.fill[local] != paper) break;
            int y = 0;
            while (y < old.pixels.height() && old.pixels.row(y)[local] == paper &&
                   (!panel.head_pixels || panel.head_pixels->row(y)[local] == paper)) ++y;
            if (y < old.pixels.height()) break;
            const auto marks = moved(x);
            if (marks < 0) break;
            if (marks) { reveal = i + 1; clear = 0; }
            else if (++clear >= 4) break;
        }
        if (!reveal || clear < 4) continue;
        (side ? proposed.right : proposed.left) = size - reveal;
        revised = true;
    }
    return revised ? std::optional{proposed} : std::nullopt;
}

// Commit a smaller anchor only once the step passed all alignment and
// output limit checks. The old immutable anchor remains available to undo.
void ScrollPanels::reveal_article(const ContextView& prior, const ContextRows& current, int dy) {
    const auto revised = wider_article(prior, current, dy);
    if (!revised) return;
    for (int side : {0, 1}) {
        auto& panel = panels_[side];
        const int columns = side ? revised->right : revised->left;
        if (!panel.anchor || !columns) continue;
        const auto& old = *panel.anchor;
        const int size = old.pixels.width(), reveal = size - columns;
        if (reveal <= 0) continue;
        const int start = side ? reveal : 0, stop = start + columns;
        const auto slice = [start, stop](const Image& image) { return image.crop({start, 0, stop, image.height()}); };
        auto anchor = std::make_shared<const Anchor>(Anchor{old.x + start, old.top, slice(old.pixels),
            {old.fill.begin() + start, old.fill.begin() + stop}, old.card_top, old.confirmed_header, old.paint_height});
        if (panel.head_pixels) {
            if (panel.head_pixels.get() == &old.pixels) panel.head_pixels = {anchor, &anchor->pixels};
            else panel.head_pixels = std::make_shared<const Image>(slice(*panel.head_pixels));
        }
        panel.extra = {};
        panel.anchor = std::move(anchor);
    }
}

ScrollPanels::Rows ScrollPanels::tail_fill(int last) const {
    Rows result{};
    for (size_t side = 0; side < panels_.size(); ++side) {
        const auto& panel = panels_[side];
        if (panel.anchor && panel.first < last && panel.end >= last) {
            result[side] = {panel.anchor->x, panel.anchor->fill};
            const auto& extra = panel.extra;
            if (extra.fill && !extra.step && extra.area.top < last && extra.area.bottom >= last)
                result[side + 2] = {extra.area.left, *extra.fill};
        }
    }
    return result;
}

ScrollPanels::Rows ScrollPanels::rows(int y, int body_top, const uint32_t* source) const {
    Rows result{};
    // If either directory starts below the leading viewport, keep the copies in place.
    const bool use_head = std::all_of(panels_.begin(), panels_.end(), [&](const Panel& panel) {
        return !panel.anchor || (panel.head_pixels && panel.head_top == body_top) ||
               panel.document_top.value_or(panel.anchor->top) == body_top;
    });
    for (size_t side = 0; side < panels_.size(); ++side) {
        const auto& panel = panels_[side];
        if (!panel.anchor || y < panel.first || y >= panel.end) continue;
        if (source && y >= panel.backdrop.top && y < panel.backdrop.bottom) {
            result[side] = {panel.backdrop.left, {source, Row::repeat}, panel.backdrop.width()};
            continue;
        }
        const auto& extra = panel.extra;
        if (extra.fill && !extra.step && y >= extra.area.top && y < extra.area.bottom)
            result[side + 2] = {extra.area.left, *extra.fill};
        const auto& anchor = *panel.anchor;
        const bool use_leading_copy = use_head && panel.head_pixels && panel.head_top == body_top;
        const auto& copy = use_leading_copy ? *panel.head_pixels : anchor.pixels;
        const int copy_top = use_leading_copy ? panel.head_top : panel.document_top.value_or(anchor.top);
        const auto paint_height = use_leading_copy ? panel.head_paint_height : anchor.paint_height;
        const int copy_end = copy_top + copy.height();
        // Trim only where the directory copy meets the synthesized fill below it.
        const int copy_height = panel.end > copy_end ? paint_height.value_or(copy.height()) : copy.height();
        const int relative = y - copy_top;
        const int tail = anchor.pixels.height() - (panel.end - y);
        if (relative >= 0 && relative < copy_height)
            result[side] = {anchor.x, std::span(copy.row(relative), static_cast<size_t>(copy.width()))};
        else if (panel.keep_card_at_end && tail >= anchor.card_top)
            result[side] = {anchor.x, std::span(anchor.pixels.row(tail), static_cast<size_t>(anchor.pixels.width()))};
        else {
            // Use the full document interval so a narrow slice of a longer fill
            // still renders. Keep the captured pixels in isolated 1–3 row bands.
            constexpr int minimum_fill_rows = 4;
            if (y < copy_top && std::min(copy_top, panel.end) - panel.first < minimum_fill_rows) continue;
            if (y >= copy_end && panel.end - std::max(copy_end, panel.first) < minimum_fill_rows) continue;
            result[side] = {anchor.x, anchor.fill};
        }
    }
    return result;
}

} // namespace wsnip::scroll_detail
