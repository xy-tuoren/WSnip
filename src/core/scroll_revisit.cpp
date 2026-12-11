#include "core/scroll_stitcher.hpp"

#include <cstring>
#include <functional>

namespace wsnip {
namespace {
struct RowProbe { int x, y; };

std::optional<RowProbe> choose_probe(const scroll_detail::Frame& frame, Rect area, unsigned bands, int skip = -1) {
    int best_y = -1, best_detail = 27;
    for (int y = area.top; y < area.bottom; ++y) {
        if (y == skip) continue;
        int detail = 0;
        for (int band = 0; band < scroll_detail::bands; ++band)
            if (bands & (1u << band)) detail += frame.rows[y][band].range;
        if (detail > best_detail) { best_detail = detail; best_y = y; }
    }
    if (best_y < 0) return {};
    const auto row = frame.image.row(best_y);
    const auto edge = std::adjacent_find(row + area.left, row + area.right, std::not_equal_to<>{});
    if (edge == row + area.right) return {};
    return RowProbe{static_cast<int>(edge - row), best_y};
}
} // namespace

ScrollStitcher::HistoryMatch ScrollStitcher::find_revisit(const Frame& frame) const {
    if (span_.first >= span_.last) return {};
    const int right = scroll_detail::scrollbar_start(width_);
    const int top = fixed_.top, bottom = height_ - fixed_.bottom;
    const auto insets = panels_.insets(width_, span_.first + top, span_.last + bottom);
    const Rect body{insets.left, top, std::min(right, width_ - insets.right), bottom};
    if (body.width() < 2) return {};
    const unsigned bands = scroll_detail::document_bands(width_, insets);
    const auto first = choose_probe(frame, body, bands);
    if (!first) return {};
    Rect other_half = body;
    const int middle = top + (bottom - top) / 2;
    if (first->y < middle) other_half.top = middle;
    else other_half.bottom = middle;
    auto second = choose_probe(frame, other_half, bands);
    if (!second) second = choose_probe(frame, body, bands, first->y);
    if (!second) return {};

    const auto matches_row = [&](const uint32_t* stored, int doc_y, int frame_y) {
        const auto panels = panels_.insets(width_, doc_y, doc_y + 1);
        int x = panels.left, stop = std::min(right, width_ - panels.right);
        if (stop - x < width_ * 3 / 10) { x = 0; stop = right; }
        return stored && std::memcmp(stored + x, frame.image.row(frame_y) + x,
                                     static_cast<size_t>(stop - x) * sizeof(uint32_t)) == 0;
    };
    const auto matches_probe = [&](const uint32_t* stored, int offset, RowProbe probe) {
        const auto row = frame.image.row(probe.y);
        return stored && stored[probe.x] == row[probe.x] && stored[probe.x + 1] == row[probe.x + 1] &&
               matches_row(stored, offset + probe.y, probe.y);
    };
    std::optional<int> found;
    // Scan the strips already held for export. One transient row is tolerated, so
    // either independent probe can admit a candidate. Check all other document rows.
    int verification_rows = 8 * body.height();
    for (const auto& [start, strip] : strips_) {
        const int begin = std::max(span_.first + first->y, start);
        const int stop = std::min(span_.last + first->y + 1, start + strip.height());
        for (int y = begin; y < stop; ++y) {
            const int offset = y - first->y;
            const bool one = matches_probe(strip.row(y - start), offset, *first);
            const bool two = matches_probe(body_row(offset + second->y), offset, *second);
            if (!one && !two) continue;
            int differences = one && two ? 0 : 1;
            for (int fy = top; fy < bottom; ++fy) {
                if (fy == first->y || fy == second->y) continue;
                // Bound full-viewport comparisons on near-identical paragraphs. A partial
                // history search cannot prove uniqueness or supply a blank-gap estimate.
                if (verification_rows-- == 0) return {{}, true};
                if (!matches_row(body_row(offset + fy), offset + fy, fy) && ++differences > 1) break;
            }
            if (differences > 1) continue;
            if (found) return {{}, true};
            found = offset;
        }
    }
    return {found};
}
} // namespace wsnip
