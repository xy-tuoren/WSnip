#pragma once

#include "core/scroll_context.hpp"

namespace wsnip::scroll_detail {

// Independent observations across a window. This is evidence for or against
// a match, never permission to copy pixels between selections on its own.
struct MotionEvidence {
    std::optional<int> dy;
    bool touches_selection{};
    bool spans_overlap{};
    bool spans_article{}; // Unique central strokes at multiple heights, away from the screen edges.
    bool proposed_supported{};
    bool tracked_margin{}; // Three views, same moving strokes. Requires an exact overlap.
};

std::optional<int> continued_margin_step(const ContextRows& prior, const ContextRows& anchor,
                                         const ContextRows& incoming, int previous_step, PanelInsets panels);

// A single changing illustration can interrupt an otherwise exact overlap.
// Require moving text beside the illustration, in addition to window-wide evidence.
Rect moving_illustration(const ContextRows& upper, const ContextRows& lower, Rect overlap, int distance);

// Find a completely unchanged cut between two disjoint selections, when
// sparse rasterization changes affect one outer column of the page.
std::optional<ContextTravel> rasterized_margin_travel(const ContextView& previous, const ContextRows& incoming,
                                                       const MotionEvidence& motion);

// A full selection has no surrounding context. Check both fixed margins
// and moving article pixels before continuing past a changed illustration.
std::optional<int> illustrated_step(const ContextRows& anchor, const ContextRows& incoming,
                                   PanelInsets panels, int previous_step, Rect* illustration = nullptr);

bool distinct_moving_rows(const ContextRows& upper, const ContextRows& lower, Rect overlap, int distance);

bool exact_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int step);

std::optional<int> continued_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int predicted);
MotionEvidence measure_motion(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int proposed = 0);

} // namespace wsnip::scroll_detail
