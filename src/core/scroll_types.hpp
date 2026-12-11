#pragma once

namespace wsnip {
enum class ScrollAxis { Vertical, Horizontal };
enum class ScrollStep { Unchanged, Started, Revisited, Extended, LostOverlap, Limit };
enum class ScrollEdge { Start, End };
} // namespace wsnip
