#pragma once

#include "core/scroll_match.hpp"

#include <optional>

namespace wsnip {

// Screen coordinates in physical pixels. Only the vertical extent can grow.
Rect scroll_context_capture(Rect selection, Rect client_on_monitor, int dpi);

namespace scroll_detail {
struct ContextSample {
    Image image;
    Rect selection;
    int position{};
};

struct ContextTravel {
    int dy;
    PanelInsets panels;
    Image gap; // Rows strictly between two disjoint selections in document order.
};

std::optional<ContextTravel> context_travel(const ContextSample& previous, const Image& incoming,
                                            PanelInsets known = {}, bool learn_panels = false);
} // namespace scroll_detail
} // namespace wsnip
