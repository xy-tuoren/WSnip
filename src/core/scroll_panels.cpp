#include "core/scroll_panels.hpp"

#include <cmath>
#include <cstring>

namespace wsnip::scroll_detail {
namespace {
constexpr int minimum_sampled_overlap = 48;

struct Motion {
    int moving{};
    int stationary{};
    int different{};

    void sample(uint32_t current, uint32_t shifted, uint32_t same_position) {
        if (current == shifted) moving += current != same_position;
        else if (current == same_position) ++stationary;
        else ++different;
    }
    int total() const { return moving + stationary + different; }
    bool follows_document() const { return moving >= 3 && moving * 5 >= total() * 3; }
    bool stays_at_edge() const {
        const int misaligned = stationary + different;
        return misaligned >= 4 && misaligned * 5 >= total() * 4;
    }
};

Rect comparison_area(const Frame& frame, Margins fixed, int dy) {
    const int bottom = frame.image.height() - fixed.bottom;
    return {0, std::max(fixed.top, fixed.top - dy), scrollbar_start(frame.image.width()), std::min(bottom, bottom - dy)};
}

std::optional<PanelGap> edge_gap(std::span<const Motion> columns, int width, bool right) {
    const int minimum_columns = std::max(4, width / 80);
    int stationary_columns = 0;
    int border = -1;
    const int count = static_cast<int>(columns.size());
    for (int index = 0; index < count; ++index) {
        const int x = right ? count - 1 - index : index;
        if (columns[x].follows_document()) {
            if (stationary_columns < minimum_columns) return {};
            const int max_panel = width * 2 / 5;
            const auto gap = right ? PanelGap{std::max(x + 1, width - max_panel), border}
                                   : PanelGap{border + 1, std::min(x, max_panel)};
            if (gap.first > gap.last) return {};
            return gap;
        }
        if (columns[x].stays_at_edge()) {
            border = x;
            ++stationary_columns;
        }
    }
    return {};
}

// A menu that stops near the end of a wheel step can still move by almost the document's
// displacement. Remember this frame only provisionally. The next step must prove a fixed panel.
std::optional<PanelGap> unsettled_edge(std::span<const Motion> columns, int width, bool right) {
    const int count = static_cast<int>(columns.size());
    const int run_required = std::max(5, width / 80);
    int run = 0, evidence = 0, border = -1;
    for (int i = 0; i < std::min(count, width * 2 / 5); ++i) {
        const int x = right ? count - 1 - i : i;
        if (columns[x].follows_document()) {
            if (++run < run_required) continue;
            if (evidence < std::max(8, width / 32) || evidence * 3 < (i + 1 - run) * 2) return {};
            // A few letters at the border can agree by chance during a partial step. The
            // next, fully stationary observation determines the paint boundary.
            return right ? PanelGap{std::max(width - width * 2 / 5, x + 1), std::min(count - 1, border + run), true}
                         : PanelGap{std::max(1, border + 1 - run), std::min(width * 2 / 5, x + 1), true};
        }
        run = 0;
        if (columns[x].total() >= 4) { ++evidence; border = x; }
    }
    return {};
}

bool follows_document(const Frame& previous, const Frame& current, Rect probe, int dy) {
    if (probe.height() < minimum_sampled_overlap || probe.empty()) return false;
    const int row_step = std::max(1, probe.height() / 144);
    const int col_step = std::max(1, probe.width() / 128);
    Motion motion;
    for (int y = probe.top; y < probe.bottom; y += row_step) {
        const auto now = current.image.row(y);
        const auto shifted = previous.image.row(y + dy);
        const auto same = previous.image.row(y);
        for (int x = probe.left; x < probe.right; x += col_step) motion.sample(now[x], shifted[x], same[x]);
    }
    return motion.moving >= 12 && motion.moving * 5 >= motion.total() * 4;
}

int color_distance(uint32_t a, uint32_t b) {
    int distance = 0;
    for (int shift = 0; shift < 24; shift += 8)
        distance += std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
    return distance;
}

// A toolbar and its shadow can be the only fixed detail in an empty
// page margin. Require shared strokes in the side below the toolbar
// before letting the panel cover any previously captured rows.
bool visible_side_strokes(const Image& before, const Image& after, Rect side) {
    int marked = 0;
    for (int y = side.top; y < side.bottom; ++y) {
        const auto* a = before.row(y);
        const auto* b = after.row(y);
        for (int x = side.left + 1; x < side.right; ++x) {
            if (a[x] == a[x - 1] || a[x] != b[x] || a[x - 1] != b[x - 1]) continue;
            if (++marked >= 4) return true;
            break;
        }
    }
    return false;
}

// The toolbar can hide on the first scroll, then reappear when a later
// directory sticks. Preserve the article beneath it, up to a clear divider.
int repeated_toolbar(const Image& first, const Image& previous, const Image& current,
                     const Image& menu, int x) {
    const int w = current.width(), limit = current.height() / 4;
    if (first.width() != w || first.height() <= limit || menu.height() <= limit) return 0;
    int y = 0, side = 0, title = 0;
    for (; y <= limit; ++y) {
        const auto* row = first.row(y);
        if (!std::equal(row, row + w, previous.row(y)) || !std::equal(row, row + w, current.row(y)) ||
            !std::equal(row + x, row + x + menu.width(), menu.row(y))) break;
        const auto detail = [&](int left, int right) {
            return std::any_of(row + left, row + right, [&](uint32_t p) { return color_distance(p, row[left]) > 72; });
        };
        side += detail(x, x + menu.width());
        title += detail(w * 2 / 5, w * 3 / 5);
    }
    if (y < 12 || y > limit || side < 4 || title < 4) return 0;
    for (int line : {y - 1, y}) {
        const auto* row = current.row(line);
        if (std::equal(row, row + w - 1, row + 1) && std::equal(row, row + w, previous.row(line))) return y;
    }
    return 0;
}

// Check the excluded columns in viewport coordinates before treating them as a fixed directory.
bool panel_stays_put(const Image& previous, const Image& current, Rect area) {
    const int row_step = std::max(1, area.height() / 96);
    const int column_step = std::max(1, area.width() / 96);
    int same = 0, sampled = 0;
    for (int y = area.top; y < area.bottom; y += row_step) {
        const auto* before = previous.row(y);
        const auto* after = current.row(y);
        for (int x = area.left; x < area.right; x += column_step) {
            same += before[x] == after[x];
            ++sampled;
        }
    }
    return sampled > 0 && same * 5 >= sampled * 4;
}

// Keep the full copy for matching and undo. Only the painted copy drops an
// incomplete label, with ink on the same columns on both sides of the cut.
std::optional<int> directory_paint_height(const Image& copy, std::span<const uint32_t> fill,
                                          int x, int capture_width, std::span<const uint32_t> below) {
    const int height = copy.height();
    const int columns = std::min(copy.width(), scrollbar_start(capture_width) - x);
    if (height <= 8 || columns <= 0 || below.size() < static_cast<size_t>(columns)) return {};
    const auto ink = [&](uint32_t pixel, int column) { return color_distance(pixel, fill[column]) > 12; };
    const auto last = copy.row(height - 1);
    bool cuts_label = false;
    for (int column = 0; column < columns; ++column) {
        if (ink(last[column], column) && ink(below[column], column)) {
            cuts_label = true;
            break;
        }
    }
    if (!cuts_label) return {};

    const int floor = std::max(4, height - std::min(48, height / 2));
    for (int y = height - 2; y >= floor; --y) {
        const auto row = copy.row(y);
        int column = 0;
        while (column < columns && !ink(row[column], column)) ++column;
        if (column == columns) return y + 1;
    }
    return {};
}

std::span<const uint32_t> panel_row(std::span<const uint32_t> row, int x) {
    return row.empty() ? row : row.subspan(x);
}

int panel_boundary(const Image& image, int first, int last, int top, int bottom) {
    return panel_separator(image, first, last, top, bottom).value_or(first + (last - first) / 2);
}

// A screen-fixed button and a scrolling label can both leave a few identical letters. Only use
// a connected patch of stationary, solid ink with a two-dimensional interior as a button witness.
std::vector<Rect> panel_overlays(const Image& early, const Image& settled, Point origin, std::span<const uint32_t> fill) {
    std::vector<Rect> result;
    std::vector<uint8_t> visited;
    std::vector<Point> pending;
    const int width = early.width(), height = early.height();
    const auto same_ink = [&](int x, int y, uint32_t color) {
        return early.row(y)[x] == color && settled.row(origin.y + y)[origin.x + x] == color && fill[x] != color;
    };
    for (int y = 2; y < height - 2; y += 3) {
        for (int x = 2; x < width - 2; x += 3) {
            const auto color = early.row(y)[x];
            if ((!visited.empty() && visited[y * width + x]) || !same_ink(x, y, color)) continue;
            bool solid = true;
            for (int j = y - 2; j <= y + 2 && solid; ++j)
                for (int i = x - 2; i <= x + 2; ++i) if (!same_ink(i, j, color)) { solid = false; break; }
            if (!solid) continue;
            if (visited.empty()) visited.resize(static_cast<size_t>(width) * height);
            const auto visit = [&](Point point) {
                if (!early.bounds().contains(point)) return;
                auto& marked = visited[point.y * width + point.x];
                if (marked || !same_ink(point.x, point.y, color)) return;
                marked = 1;
                pending.push_back(point);
            };
            visit({x, y});
            Rect box{};
            int count = 0;
            while (!pending.empty()) {
                const auto point = pending.back();
                pending.pop_back();
                if (++count > 128 * 1024) return {}; // A broad background is not a small floating control.
                box = unite(box, {point.x, point.y, point.x + 1, point.y + 1});
                visit({point.x - 1, point.y}); visit({point.x + 1, point.y});
                visit({point.x, point.y - 1}); visit({point.x, point.y + 1});
            }
            if (box.width() >= 12 && box.height() >= 8 && box.height() <= height / 3 && count * 2 >= box.width() * box.height()) {
                if (result.size() == 8) return {}; // Inconclusive on a dense field of colored tiles.
                result.push_back(box);
            }
        }
    }
    return result;
}

// A directory can travel part of a wheel step before it sticks. Keep the early pixels and
// complete the missing lines from the settled panel only after proving a unique shift.
void complete_sticking_panel(Image& early, const Image& settled, const Image& next, Point origin, int travel, int verified, int hidden,
                             std::span<const uint32_t> fill, int anchor_top, const std::map<int, Image>* history) {
    const int height = early.height(), width = early.width();
    const int limit = std::min(travel, height - std::max(48, height / 2));
    const Rect area{origin.x, origin.y, origin.x + width, origin.y + height};
    if (limit <= 0 || intersect(settled.bounds(), area) != area || intersect(next.bounds(), area) != area) return;
    const auto stable = [&](int y) { return settled.row(origin.y + y) + origin.x; };
    const auto extend = [&](int offset) {
        Image completed(width, height + offset);
        std::copy(early.pixels().begin(), early.pixels().end(), completed.row(0));
        for (int y = height - offset; y < height; ++y)
            std::copy_n(stable(y), width, completed.row(y + offset));
        return completed;
    };
    // Only append the newly exposed tail of an independently confirmed shift.
    if (verified > 0 && verified <= limit) {
        early = extend(verified);
        return;
    }
    const size_t bytes = static_cast<size_t>(width) * sizeof(uint32_t);
    int witness = -1, changed = 0;
    // A newly pinned toolbar covers the same prefix in both settled views. Preserve the early pixels there.
    for (int y = hidden + 1; y < height - limit; ++y) {
        if (std::memcmp(stable(y), stable(y - 1), bytes) && std::memcmp(stable(y), early.row(y), bytes) && ++changed >= 3) {
            witness = y;
            break;
        }
    }
    if (witness < 0) return;
    for (int y = hidden; y < height; ++y)
        if (std::memcmp(stable(y), next.row(origin.y + y) + origin.x, bytes)) return;

    auto overlays = hidden ? std::vector<Rect>{} : panel_overlays(early, settled, origin, fill);
    const auto covered = [&](int x, int y) {
        return early.row(y)[x] == stable(y)[x] && std::any_of(overlays.begin(), overlays.end(),
            [=](Rect box) { return box.contains({x, y}); });
    };
    const auto matches = [&](int y, int shifted) {
        const auto* before = early.row(shifted);
        const auto* after = stable(y);
        if (!std::memcmp(before, after, bytes)) return true;
        if (overlays.empty()) return false;
        for (int x = 0; x < width; ++x)
            if (before[x] != after[x] && !covered(x, shifted) && !covered(x, y)) return false;
        return true;
    };
    int offset = 0;
    for (int dy = 1; dy <= limit; ++dy) {
        if (!matches(witness, witness + dy)) continue;
        int y = hidden;
        while (y < height - dy && matches(y, y + dy)) ++y;
        if (y != height - dy) continue;
        if (offset) return; // Repeated rows support more than one location.
        offset = dy;
    }
    if (!offset) return;
    // A solid badge can overlap itself on a short wheel step. Keep it if both captures agree
    // at the document displacement. A true screen-fixed control disagrees at its outline.
    std::erase_if(overlays, [&](Rect box) {
        const size_t row_bytes = static_cast<size_t>(box.width()) * sizeof(uint32_t);
        for (int y = box.top; y < box.bottom; ++y) {
            if (y + offset < height && std::memcmp(early.row(y + offset) + box.left, stable(y) + box.left, row_bytes)) return false;
            if (y >= offset && std::memcmp(early.row(y) + box.left, stable(y - offset) + box.left, row_bytes)) return false;
        }
        return true;
    });
    Image completed = extend(offset);
    for (const Rect box : overlays) {
        // Keep an earlier strip when its source viewport saw behind the button. For a forward
        // extension, the end of the strip was the bottom of that viewport's scrolling body.
        for (int dest = std::max(offset, box.top); dest < box.bottom + offset; ++dest) {
            const int y = dest - offset;
            const uint32_t* earlier = nullptr;
            int screen_y = 0;
            const int world = anchor_top + dest;
            if (history) {
                const auto next_strip = history->upper_bound(world);
                if (next_strip != history->begin()) {
                    const auto& [top, strip] = *std::prev(next_strip);
                    const int end = top + strip.height();
                    const int captured_at = end - height;
                    if (world < end && strip.height() <= height && captured_at < anchor_top + offset) {
                        screen_y = world - captured_at;
                        earlier = strip.row(world - top) + origin.x;
                    }
                }
            }
            for (int x = box.left; x < box.right; ++x) {
                if (dest < height && !covered(x, dest)) continue;
                if (!covered(x, y)) completed.row(dest)[x] = stable(y)[x];
                else if (earlier && !covered(x, screen_y)) completed.row(dest)[x] = earlier[x];
                else completed.row(dest)[x] = fill[x];
            }
        }
    }
    early = std::move(completed);
}

std::optional<int> panel_seam(const Image& previous, const Image& image, int previous_edge, int edge,
                              int panel_start, int panel_width) {
    const int direction = edge > previous_edge ? 1 : -1;
    const int right = scrollbar_start(image.width());
    const int panel_right = std::min(right, panel_start + panel_width);
    const int stride = std::max(1, right / 96);
    const int outer = panel_start == 0 ? 0 : image.width() - 1;
    // The transition must reach the outside edge. A selection highlight can change almost the entire panel row.
    for (int y = previous_edge; y != edge; y += direction) {
        if (y <= 0 || y >= image.height()) continue;
        const auto row = image.row(y), adjacent = image.row(y - 1);
        if (color_distance(row[outer], adjacent[outer]) <= 24) continue;
        int panel_changes = 0, panel_samples = 0, document_changes = 0, document_samples = 0;
        for (int x = 0; x < right; x += stride) {
            const bool changed = color_distance(row[x], adjacent[x]) > 24;
            if (x >= panel_start && x < panel_right) { ++panel_samples; panel_changes += changed; }
            else { ++document_samples; document_changes += changed; }
        }
        if (panel_samples >= 3 && document_samples >= 12 && panel_changes * 8 >= panel_samples * 7 &&
            document_changes * 8 >= document_samples * 7) {
            // A fixed label can have a strong horizontal edge next to a
            // moving picture. The directory itself must have changed here.
            if (std::equal(row + panel_start, row + panel_right, previous.row(y) + panel_start) &&
                std::equal(adjacent + panel_start, adjacent + panel_right, previous.row(y - 1) + panel_start)) continue;
            return y;
        }
    }
    return {};
}

// A sticky directory moves when the viewport crosses its container boundary.
// The background on either side of that boundary can be identical. Locate the
// seam from the directory's clipped text, after proving it was fixed before.
std::optional<int> displaced_panel(const Image& copy, const Image& previous, const Image& current,
                                   Point origin, int height, int dy, std::span<const uint32_t> fill) {
    if (copy.height() != height) return {};
    const int limit = std::min(std::abs(dy), height - minimum_sampled_overlap);
    if (limit < 1) return {};
    const size_t bytes = static_cast<size_t>(copy.width()) * sizeof(uint32_t);
    const auto matches = [&](const Image& image, int y, int shift) {
        return std::memcmp(copy.row(y), image.row(origin.y + y + shift) + origin.x, bytes) == 0;
    };
    bool changed = false;
    for (int y = 0; y < height; ++y) {
        if (!matches(previous, y, 0)) return {};
        changed = changed || !matches(current, y, 0);
    }
    if (!changed) return {};

    // Look for an ink row that every possible overlap includes. Checking it first
    // skips long runs of identical background when most offsets are wrong.
    const int first = dy < 0 ? 0 : limit;
    const int last = dy < 0 ? height - limit : height;
    int ink = first;
    while (ink < last && std::equal(fill.begin(), fill.end(), copy.row(ink))) ++ink;
    std::optional<int> result;
    for (int distance = 1; distance <= limit; ++distance) {
        const int shift = dy < 0 ? distance : -distance;
        if (ink < last && !matches(current, ink, shift)) continue;
        const int top = std::max(0, -shift), bottom = std::min(height, height - shift);
        int y = top, witnesses = 0;
        for (; y < bottom && matches(current, y, shift); ++y) {
            if (!std::equal(fill.begin(), fill.end(), copy.row(y)) && !matches(current, y, 0)) ++witnesses;
        }
        if (y != bottom || witnesses < 12) continue;
        if (result) return {}; // Repeated text may fit more than one offset.
        result = shift;
    }
    return result;
}

int panel_card_top(const Image& panel, std::span<const uint32_t> fill) {
    const int height = panel.height(), width = panel.width();
    int top = height;
    // A block of different background reaching the lower edge may be a card.
    // Only keep it at the end when an appended viewport confirms its pixels.
    const int limit = height - height / 3;
    while (top > limit) {
        int changed = 0;
        for (int x = 0; x < width; ++x) changed += color_distance(panel.row(top - 1)[x], fill[x]) > 24;
        if (changed * 4 < width * 3) break;
        --top;
    }
    return top > limit && height - top >= 8 ? top : 0;
}

bool matches_panel_card(const Image& old, const Image& frame, Point origin, int height, int first) {
    if (!first || old.height() != height) return false;
    const auto bytes = static_cast<size_t>(old.width()) * sizeof(uint32_t);
    for (int y = first; y < height; ++y)
        if (std::memcmp(old.row(y), frame.row(origin.y + y) + origin.x, bytes)) return false;
    return true;
}
} // namespace

std::optional<int> panel_separator(const Image& anchor, int first, int last, int top, int bottom) {
    std::optional<int> best;
    int best_contrast = 12;
    const int stride = std::max(1, (bottom - top + 63) / 64);
    // A separator or a persistent change in background gives a more precise edge than the middle of a blank gap.
    for (int x = first; x <= last; ++x) {
        int votes = 0, contrast = 0, sampled = 0;
        for (int y = top; y < bottom; y += stride) {
            const auto row = anchor.row(y);
            const int difference = color_distance(row[x - 1], row[x]);
            votes += difference > 12;
            contrast += difference;
            ++sampled;
        }
        if (sampled && votes * 4 >= sampled * 3 && contrast / sampled > best_contrast) {
            best_contrast = contrast / sampled;
            best = x;
        }
    }
    return best;
}

bool body_matches(const Frame& previous, const Frame& current, Margins fixed, int dy, PanelInsets insets) {
    const auto area = comparison_area(current, fixed, dy);
    const int left = insets.left;
    const int right = std::min(area.right, current.image.width() - insets.right);
    if (right - left < current.image.width() * 3 / 10 || area.height() < min_displacement_overlap) return false;
    const int stride = dy == 0 ? 1 : std::max(1, (area.height() + 143) / 144);
    int distinct = 0, mismatched = 0, sampled = 0;
    const auto bytes = static_cast<size_t>(right - left) * sizeof(uint32_t);
    for (int y = area.top; y < area.bottom; y += stride) {
        const auto now = current.image.row(y) + left;
        const auto shifted = previous.image.row(y + dy) + left;
        ++sampled;
        if (std::memcmp(now, shifted, bytes)) {
            if (dy == 0) return false;
            ++mismatched;
        } else if (std::memcmp(now, previous.image.row(y) + left, bytes)) ++distinct;
    }
    // A short overlap can have only two lines of text. Require pixel agreement over the
    // whole article and evidence of movement in a substantial part of those rows.
    if (area.height() < minimum_sampled_overlap)
        return dy && mismatched == 0 && distinct >= std::max(8, sampled / 3);
    return dy == 0 || (distinct >= 3 && mismatched <= std::max(2, sampled / 8));
}

PanelGaps detect_panels(const Frame& previous, const Frame& current, Margins fixed, int dy) {
    const auto area = comparison_area(current, fixed, dy);
    const int width = current.image.width();
    if (width < 160 || std::abs(dy) < 2 || area.height() < min_displacement_overlap) return {};
    const int stride = std::max(1, (area.height() + 143) / 144);
    std::vector<Motion> columns(area.width());
    for (int y = area.top; y < area.bottom; y += stride) {
        const auto now = current.image.row(y);
        const auto shifted = previous.image.row(y + dy);
        const auto same = previous.image.row(y);
        for (int x = 0; x < area.right; ++x) columns[x].sample(now[x], shifted[x], same[x]);
    }
    PanelGaps gaps{edge_gap(columns, width, false), edge_gap(columns, width, true)};
    if (!gaps[0] && !gaps[1]) return {};
    const bool short_overlap = area.height() < minimum_sampled_overlap;
    if (!short_overlap) {
        if (!gaps[0]) gaps[0] = unsettled_edge(columns, width, false);
        else if (!gaps[1]) gaps[1] = unsettled_edge(columns, width, true);
    }
    const int left = gaps[0] ? panel_boundary(previous.image, gaps[0]->first, gaps[0]->last, fixed.top,
                                             previous.image.height() - fixed.bottom) : 0;
    const int right = gaps[1] ? panel_boundary(previous.image, gaps[1]->first, gaps[1]->last, fixed.top,
                                              previous.image.height() - fixed.bottom) : width;
    if (short_overlap) {
        const int bottom = current.image.height() - fixed.bottom;
        if ((left && !panel_stays_put(previous.image, current.image, {0, fixed.top, left, bottom})) ||
            (right < width && !panel_stays_put(previous.image, current.image, {right, fixed.top, width, bottom}))) return {};
        return body_matches(previous, current, fixed, dy, {left, width - right}) ? gaps : PanelGaps{};
    }
    if (body_matches(previous, current, fixed, dy, {left, width - right})) return gaps;
    // On the step that a directory sticks, a boundary column may still follow the menu. Verify the
    // displacement on the known article columns. Subsequent observations narrow the boundary for painting.
    const int inner_left = gaps[0] ? gaps[0]->last : left;
    const int inner_right = gaps[1] ? gaps[1]->first : right;
    if ((inner_left != left || inner_right != right) &&
        body_matches(previous, current, fixed, dy, {inner_left, width - inner_right})) return gaps;
    // A fixed button can obscure two short runs of rows in the scrolling area. Confirm the shift
    // across the document bands before locking the other, already stationary sidebar.
    const auto document = document_bands(width, {inner_left, width - inner_right});
    if (verify_local_changes(previous, current, fixed, dy, document, {})) return gaps;
    return {};
}

void ScrollPanels::restore(Snapshot snapshot) {
    panels_ = std::move(snapshot);
    clear_candidates();
}

void ScrollPanels::observe(const Frame& previous, const Frame& current, Margins fixed, const PanelGaps& gaps,
                           int previous_position, int position, Rect old_body, Rect body, const std::map<int, Image>& strips,
                           BoundaryRows boundary, int hidden_top) {
    const int dy = position - previous_position;
    if (std::abs(dy) < 2 && old_body == body) return;
    const int width = current.image.width(), bottom = current.image.height() - fixed.bottom;
    const Rect range{0, std::min(previous_position, position) + fixed.top, width,
                     std::max(previous_position, position) + bottom};
    const bool prepended = body.top < old_body.top;
    for (size_t side = 0; side < panels_.size(); ++side) {
        auto& panel = panels_[side];
        auto& candidate = pending_[side];
        const auto update_head = [&] {
            if (!prepended || panel.document_top || panel.first > body.top || panel.anchor->top <= body.top) return;
            const auto& anchor = *panel.anchor;
            remember_head(panel, previous.image, current.image,
                          {anchor.x, fixed.top, anchor.x + anchor.pixels.width(), bottom}, body.top, boundary.current);
        };
        if (panel.anchor) {
            const bool before = prepended && panel.first <= old_body.top;
            const bool after = body.bottom > old_body.bottom && panel.end >= old_body.bottom;
            if (!before && !after) continue;
            extend_side(panel, previous.image, current.image, fixed, gaps[side], previous_position, position, old_body, body, strips);
            const int old_edge = before ? old_body.top : old_body.bottom;
            const int new_edge = before ? body.top : body.bottom;
            const auto& anchor = *panel.anchor;
            if (const auto shift = displaced_panel(anchor.pixels, previous.image, current.image,
                    {anchor.x, fixed.top}, bottom - fixed.top, dy, anchor.fill)) {
                const int seam = position + (before ? fixed.top : bottom) + *shift;
                if (before && seam >= new_edge && seam <= old_edge) {
                    panel.document_top = seam;
                    panel.first = seam;
                    panel.head_pixels.reset();
                    continue;
                }
                if (after && seam >= old_edge && seam <= new_edge) {
                    panel.end = seam;
                    panel.keep_card_at_end = false;
                    continue;
                }
            }
            if (const auto seam = panel_seam(previous.image, current.image, old_edge - position, new_edge - position,
                                              panel.anchor->x, panel.anchor->pixels.width())) {
                if (before) panel.first = *seam + position;
                else {
                    panel.end = *seam + position;
                    panel.keep_card_at_end = false;
                }
                continue;
            }
            auto probe = comparison_area(current, fixed, dy);
            probe.left = panel.anchor->x;
            probe.right = std::min(probe.right, probe.left + panel.anchor->pixels.width());
            if (follows_document(previous, current, probe, dy)) continue;
            if (before) {
                panel.first = body.top;
                update_head();
            }
            if (after) {
                panel.end = body.bottom;
                panel.keep_card_at_end = matches_panel_card(anchor.pixels, current.image, {anchor.x, fixed.top},
                                                            bottom - fixed.top, anchor.card_top);
            }
            continue;
        }
        const auto& gap = gaps[side];
        if (!gap) {
            if (std::abs(dy) >= 2) candidate.reset();
            continue;
        }
        const int first = candidate ? std::max(candidate->gap.first, gap->first) : 1;
        const int end = candidate ? std::min(candidate->gap.last, gap->last) : 0;
        if (first > end || gap->tentative) {
            const Rect crop = side == 0 ? Rect{0, fixed.top, gap->last + 1, bottom}
                                        : Rect{gap->first - 1, fixed.top, width, bottom};
            const auto row = panel_row(boundary.previous, crop.left);
            const auto below = row.first(std::min(row.size(), static_cast<size_t>(crop.width())));
            candidate = Candidate{*gap, range, previous_position + fixed.top, previous.image.crop(crop),
                                  {below.begin(), below.end()}};
            continue;
        }
        const int origin = side == 0 ? 0 : candidate->gap.first - 1;
        const int border = origin + panel_boundary(candidate->pixels, first - origin, end - origin,
                                                    0, candidate->pixels.height());
        const int start_x = side == 0 ? 0 : border;
        const int offset_x = start_x - origin;
        const int columns = side == 0 ? border : width - border;
        if (hidden_top > fixed.top && !visible_side_strokes(previous.image, current.image,
                                                            {start_x, hidden_top, start_x + columns, bottom})) {
            candidate.reset();
            continue;
        }
        auto image = candidate->pixels.crop({offset_x, 0, offset_x + columns, candidate->pixels.height()});
        if (!image.empty()) {
            auto fill = panel_background(image, image.bounds());
            const int card = panel_card_top(image, fill);
            if (card) fill = panel_background(image, {0, 0, columns, card});
            else if (boundary.next && !visible_panel_background(image, image.bounds(), fill)) {
                if (const auto paper = boundary.exposed_paper(start_x, columns))
                    std::fill(fill.begin(), fill.end(), *paper);
            }
            const int captured_height = image.height();
            if (dy > 0) {
                const bool appending = old_body.top == fixed.top && old_body.bottom == previous_position + bottom;
                const int travel = previous_position + fixed.top - candidate->anchor_top;
                complete_sticking_panel(image, previous.image, current.image, {start_x, fixed.top}, travel,
                                        candidate->gap.verified_travel, hidden_top, fill, candidate->anchor_top, appending ? &strips : nullptr);
            }
            const bool same_height = image.height() == captured_height;
            if (!same_height) {
                // A partial first step may put most of a letter stem in
                // one column of the old crop. Check the background again
                // after the menu stops. Never change the captured rows.
                const Rect area{start_x, fixed.top, start_x + columns, bottom};
                auto settled = panel_background(previous.image, area);
                if (settled != fill && visible_panel_background(previous.image, area, settled)) {
                    bool stable = true;
                    for (int y = area.top; stable && y < area.bottom; ++y)
                        stable = std::equal(previous.image.row(y) + area.left, previous.image.row(y) + area.right,
                                            current.image.row(y) + area.left);
                    if (stable) fill = std::move(settled);
                }
            }
            // After extending the copy, the cut lies just below the
            // settled crop, no longer just below the first one.
            const auto below = same_height ? panel_row(candidate->below, offset_x) : panel_row(boundary.previous, start_x);
            const auto paint_height = directory_paint_height(image, fill, start_x, width, below);
            const int card_top = same_height ? card : 0;
            auto anchor = Anchor{start_x, candidate->anchor_top, std::move(image), std::move(fill), card_top, 0, paint_height};
            panel = {std::make_shared<const Anchor>(std::move(anchor)),
                     std::max(body.top, std::min(range.top, candidate->region.top)),
                     std::min(body.bottom, std::max(range.bottom, candidate->region.bottom)), {}, 0};
            if (dy > 0 && !fixed.top && !body.top && panel.first == candidate->anchor_top &&
                panel.first >= bottom / 4 && !strips.empty() && strips.begin()->first == 0)
                panel.first += repeated_toolbar(strips.begin()->second, previous.image, current.image,
                                                panel.anchor->pixels, start_x);
            update_head();
        }
        candidate.reset();
    }
}

std::optional<PanelInsets> ScrollPanels::context_insets(const Image& capture, Rect selection, int first) const {
    const int end = first + selection.height();
    for (const auto& panel : panels_) {
        if (!panel.anchor || panel.first >= end || panel.end <= first) continue;
        if (panel.first > first || panel.end < end) return {}; // The viewport crosses the end of the directory.
        const auto& anchor = *panel.anchor;
        const Rect area{anchor.x, selection.top, anchor.x + anchor.pixels.width(), selection.bottom};
        // A button may cover the selected rows. An exact copy of the
        // already verified panel is sufficient, including the button.
        const auto matches = [&] {
            if (area.height() != anchor.pixels.height()) return false;
            for (int y = 0; y < area.height(); ++y) {
                const auto* row = capture.row(area.top + y) + area.left;
                if (!std::equal(row, row + area.width(), anchor.pixels.row(y))) return false;
            }
            return true;
        };
        if (!matches() && !visible_panel_background(capture, area, anchor.fill)) return {};
    }
    return insets(capture.width(), first, end);
}

void ScrollPanels::observe_context(const Frame& previous, const Frame& current, Margins fixed, int previous_position, int position,
                                   std::optional<int> new_head, const ContextTravel& travel, BoundaryRows boundary) {
    clear_candidates();
    const auto verified = travel.panels;
    const auto& background = travel.background;
    const int width = previous.image.width(), bottom = previous.image.height() - fixed.bottom;
    const int top = previous_position + fixed.top;
    for (size_t side = 0; side < panels_.size(); ++side) {
        const int columns = side == 0 ? verified.left : verified.right;
        if (!columns) continue;
        auto& panel = panels_[side];
        if (panel.anchor && travel.directory_end) {
            panel.end = *travel.directory_end;
            continue;
        }
        if (panel.anchor && travel.directory_heads[side]) {
            // The unpinned prefix belongs to the document. Its rows have
            // already been captured, including any gap before the selection.
            panel.document_top = *travel.directory_heads[side];
            panel.first = travel.directory_start.value_or(*panel.document_top);
            panel.head_pixels.reset();
            panel.head_paint_height.reset();
            panel.end = std::max(panel.end, position + bottom);
            continue;
        }
        if (!panel.anchor) {
            const int x = side == 0 ? 0 : width - columns;
            auto pixels = previous.image.crop({x, fixed.top, x + columns, bottom});
            auto fill = background[side] ? std::vector<uint32_t>(columns, *background[side])
                                         : panel_background(pixels, pixels.bounds());
            if (travel.header.travel > 0) {
                const int shift = travel.header.travel;
                Image extended(columns, pixels.height() + shift);
                std::copy(pixels.pixels().begin(), pixels.pixels().end(), extended.row(0));
                const int original = static_cast<int>(boundary.original.size() / width);
                for (int y = 0; y < shift; ++y) {
                    const auto* row = y < original ? boundary.original.data() + static_cast<size_t>(y) * width
                                                   : current.image.row(bottom - shift + y);
                    std::copy_n(row + x, columns, extended.row(pixels.height() + y));
                }
                if (!background[side])
                    fill = panel_background(current.image, {x, travel.header.covered, x + columns, bottom});
                pixels = std::move(extended);
            }
            const auto below = travel.header.travel ? boundary.current : boundary.previous;
            const auto paint_height = directory_paint_height(pixels, fill, x, width, panel_row(below, x));
            panel = {std::make_shared<const Anchor>(Anchor{x, top, std::move(pixels), std::move(fill), 0, travel.header.top, paint_height}),
                     top - travel.directory_prefix, previous_position + bottom, {}, 0};
        }
        panel.first = std::min(panel.first, position + fixed.top);
        panel.end = std::max(panel.end, position + bottom);
        if (travel.panel_footer) panel.footer = travel.panel_footer;
        if (new_head && panel.anchor->top > *new_head + fixed.top) {
            const auto& anchor = *panel.anchor;
            remember_head(panel, previous.image, current.image,
                          {anchor.x, fixed.top, anchor.x + anchor.pixels.width(), bottom}, *new_head + fixed.top,
                          boundary.current, travel.header.covered);
        }
    }
}

PanelInsets ScrollPanels::insets(int width, int first, int end) const {
    PanelInsets result;
    if (const auto& left = panels_[0]; left.anchor && left.first < end && left.end > first)
        result.left = left.anchor->pixels.width();
    if (const auto& right = panels_[1]; right.anchor && right.first < end && right.end > first)
        result.right = width - right.anchor->x;
    return result;
}

PanelInsets ScrollPanels::repair_insets(int width, int first, int end) const {
    auto result = insets(width, first, end);
    // Until a possible directory is confirmed, a stationary label is not evidence that the
    // matching article row behind a button changed. Keep the existing strip in that area.
    if (pending_[0] && !pending_[0]->gap.tentative) result.left = std::max(result.left, pending_[0]->gap.first);
    if (pending_[1] && !pending_[1]->gap.tentative) result.right = std::max(result.right, width - pending_[1]->gap.last);
    // Protect a newly stationary label from floating-button repair even
    // before a second step authorizes filling the repeated columns.
    for (const auto& panel : panels_) {
        const auto area = panel.extra.area;
        if (area.empty() || area.top >= end || area.bottom <= first) continue;
        if (panel.anchor->x) result.right = std::max(result.right, width - area.left);
        else result.left = std::max(result.left, area.right);
    }
    return result;
}

void ScrollPanels::remember_head(Panel& panel, const Image& previous, const Image& current, Rect area, int top,
                                 std::span<const uint32_t> below, int covered) {
    // A page heading can push the directory down. Require the same content
    // at the first unobscured row, below any independently verified tint.
    const int first = area.top + covered;
    const Rect leading_rows{area.left, first, area.right, std::min(area.bottom, first + current.height() / 8)};
    const auto same_pixels = [&](const Image& pixels, int start = 0) {
        if (pixels.height() != area.height() || start >= area.height()) return false;
        const auto bytes = static_cast<size_t>(area.width()) * sizeof(uint32_t);
        for (int y = start; y < pixels.height(); ++y)
            if (std::memcmp(pixels.row(y), current.row(area.top + y) + area.left, bytes)) return false;
        return true;
    };
    // A short step after undo may have only the selected rows. Reuse
    // the verified footer only if the whole suffix still agrees.
    if (!panel_stays_put(previous, current, leading_rows) &&
        !(panel.footer && same_pixels(panel.anchor->pixels, panel.footer))) return;
    if (same_pixels(panel.anchor->pixels)) {
        panel.head_pixels = {panel.anchor, &panel.anchor->pixels};
        panel.head_paint_height = panel.anchor->paint_height;
    } else if (!panel.head_pixels || !same_pixels(*panel.head_pixels)) {
        panel.head_pixels = std::make_shared<const Image>(current.crop(area));
        panel.head_paint_height.reset();
    }
    if (!below.empty())
        panel.head_paint_height = directory_paint_height(*panel.head_pixels, panel.anchor->fill, area.left,
                                                        current.width(), panel_row(below, area.left));
    panel.head_top = top;
}

size_t ScrollPanels::replaced_bytes(const Snapshot& old) const {
    size_t bytes = 0;
    for (size_t side = 0; side < panels_.size(); ++side) {
        const auto& panel = old[side];
        if (panel.anchor && panel.anchor != panels_[side].anchor)
            bytes += panel.anchor->pixels.pixels().size_bytes() + panel.anchor->fill.size() * sizeof(uint32_t);
        if (panel.head_pixels && panel.head_pixels != panels_[side].head_pixels &&
            panel.head_pixels.get() != &panel.anchor->pixels) bytes += panel.head_pixels->pixels().size_bytes();
        if (panel.extra.fill && panel.extra.fill != panels_[side].extra.fill)
            bytes += panel.extra.fill->size() * sizeof(uint32_t);
    }
    return bytes;
}

} // namespace wsnip::scroll_detail
