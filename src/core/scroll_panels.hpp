#pragma once

#include "core/scroll_match.hpp"

#include <memory>

namespace wsnip::scroll_detail {

PanelGaps detect_panels(const Frame& previous, const Frame& current, Margins fixed, int displacement);
bool body_matches(const Frame& previous, const Frame& current, Margins fixed, int displacement, PanelInsets insets);

// Keep the original strips for alignment and undo. Only preview and export apply the panels.
class ScrollPanels {
    struct Anchor {
        int x;
        int top;
        Image pixels;
        std::vector<uint32_t> fill;
    };
    struct Panel {
        std::shared_ptr<const Anchor> anchor;
        int first{};
        int end{};
    };
    struct Candidate {
        PanelGap gap;
        Rect region;
        int anchor_top;
        Image pixels;
    };

public:
    using Snapshot = std::array<Panel, 2>;
    struct Row {
        int x{};
        std::span<const uint32_t> pixels;
    };

    Snapshot snapshot() const { return panels_; }
    void restore(Snapshot snapshot);
    void clear_candidates() { pending_ = {}; }
    void observe(const Frame& previous, const Frame& current, Margins fixed, const PanelGaps& gaps,
                 int previous_position, int position, Rect old_body, Rect body);
    PanelInsets insets(int width, int first, int end) const;
    std::array<Row, 2> rows(int y) const;

private:
    Snapshot panels_;
    std::array<std::optional<Candidate>, 2> pending_;
};

} // namespace wsnip::scroll_detail
