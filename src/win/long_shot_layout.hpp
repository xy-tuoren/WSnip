#pragma once

#include "core/geometry.hpp"

namespace wsnip::win {

inline constexpr int scroll_button_count = 10;

struct LongShotLayout {
    Rect controls;
    Rect preview;
    Rect bar;
    std::array<Rect, scroll_button_count> buttons{};
    Rect status;
    Rect thumb;
};

struct AutoScrollTargets {
    std::array<Point, 3> points{};
    int count{};
};

// Physical screen pixels. Prefer the article, then try either side of a split view.
AutoScrollTargets auto_scroll_targets(Rect selection, Rect client, int dpi);

// Physical pixels relative to the selection. A square badge contains only the arrow.
Rect scroll_hint_badge(Point selection, int dpi, int text_width);

struct ScrollEdgeMarker { Point from, to; Rect label; };
ScrollEdgeMarker scroll_edge_marker(Rect image, bool horizontal, bool at_start, int dpi, Point text_size);

LongShotLayout layout_long_shot(Rect selection, Rect work, int dpi, bool horizontal);

} // namespace wsnip::win
