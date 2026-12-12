#pragma once

#include "core/scroll_match.hpp"
#include "core/scroll_types.hpp"

#include <memory>
#include <optional>

namespace wsnip {

// Swap axes without reversing the scrolling direction, including on negative-coordinate monitors.
constexpr Rect scroll_axes(Rect box, ScrollAxis axis) {
    return axis == ScrollAxis::Horizontal ? Rect{box.top, box.left, box.bottom, box.right} : box;
}

// Screen coordinates in physical pixels. Grow only along the scrolling axis.
Rect scroll_context_capture(Rect selection, Rect client_on_monitor, int dpi, ScrollAxis axis = ScrollAxis::Vertical);

namespace scroll_detail {
struct GutterSeed;
struct ContextSample {
    Image image;
    Rect selection;
    int position{};
    PanelInsets gutters{};
    std::shared_ptr<const GutterSeed> seed{};
    Rect moving_rows{}; // Selection and the surrounding rows verified at this geometry.
    Rect edge_body{}; // Body witnessed at the last displacement, excluding fixed side panels.
};

struct ContextTravel {
    int dy;
    PanelInsets panels;
    Image gap; // Rows strictly between two disjoint selections in document order.
    Image extension; // Complete added rows when a screen-fixed texture needs a continuous phase.
    PanelInsets gutters{};
    bool original_phase{};
};

std::vector<uint64_t> context_landmarks(const Image& image, Rect body);
std::optional<ContextTravel> context_travel(const ContextSample& previous, const Image& incoming,
                                            PanelInsets known = {}, bool first_move = false);
bool context_rejects_step(const ContextSample& previous, const Image& incoming, int proposed,
                          const ContextSample* prior, bool recovering);
struct ContextBarTravel {
    Margins fixed;
    ContextTravel travel;
};

std::optional<ContextBarTravel> context_bar_travel(const ContextSample& previous, const Image& incoming, Margins fixed,
                                                   bool detect_fixed, std::optional<int> proposed, bool& conflicting);
Rect moving_context_rows(const ContextSample& previous, const Image& incoming, int dy, PanelInsets excluded);
bool context_body_changed(const Image& previous, const Image& incoming, Rect body);
} // namespace scroll_detail
} // namespace wsnip
