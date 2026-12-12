#pragma once

#include "core/scroll_context.hpp"

namespace wsnip::scroll_detail {

// Independent observations across a window. This is evidence for or against
// a match, never permission to copy pixels between selections on its own.
struct MotionEvidence {
    std::optional<int> dy;
    bool touches_selection{};
    bool spans_overlap{};
    bool proposed_supported{};
};

bool exact_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int step);

std::optional<int> continued_translation(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int predicted);
MotionEvidence measure_motion(const ContextRows& anchor, const ContextRows& incoming, Rect selected, int proposed = 0);

} // namespace wsnip::scroll_detail
