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

// Both frames already agree from row y through the end of the window.
bool banner_boundary(const ContextRows& a, const ContextRows& b, int y);

// A fast first step can carry a directory past its resting position.
// The article and the links then travel in opposite directions.
struct SidebarMotion {
    int article, menu, top, bottom;
    PanelInsets panels;
};
std::optional<SidebarMotion> sidebar_motion(const ContextRows& before, const ContextRows& after, Rect crop,
                                            const SidebarMotion* first = nullptr);
std::optional<uint32_t> sidebar_origin(const ContextRows& first, const ContextRows& settled,
                                       const SidebarMotion& motion, int shift);

// The same article may still be on screen after a scrollbar changes
// the available text width. Zero means hold the current, unmodified image.
struct LayoutMotion {
    int step{};
    bool reflowed{};
};
std::optional<LayoutMotion> layout_motion(ContextView prior, ContextRows current, PanelInsets panels, bool reflowed);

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
bool rasterized_article_ends(const ContextRows& upper, const ContextRows& lower, Rect overlap, int step, Rect crop);

bool exact_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int step);

std::optional<int> continued_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int predicted);
MotionEvidence measure_motion(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int proposed = 0);

} // namespace wsnip::scroll_detail
