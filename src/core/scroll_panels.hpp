#pragma once

#include "core/scroll_context.hpp"

#include <map>
#include <memory>

namespace wsnip::scroll_detail {

std::vector<uint32_t> panel_background(const Image& image, Rect area);
bool visible_panel_background(const Image& image, Rect area, std::span<const uint32_t> fill);
std::optional<int> panel_separator(const Image& image, int first, int last, int top, int bottom);
std::optional<Match> sticking_header_match(const ContextRows& previous, const ContextRows& current,
                                         Rect selected, std::optional<int> rejected = {}, bool* shared_motion = nullptr);
std::optional<Match> stopped_header_match(const ContextRows& previous, const ContextRows& current,
                                         PanelInsets panels, std::optional<int> proposed = {}, bool cropped = false);
std::optional<ContextTravel> stopping_directories(const ContextRows& previous, const ContextRows& middle,
                                                   const ContextRows& current, const Match& settled);
std::optional<ContextTravel> stopping_sidebar(const Image& anchor, const Image& pending, const Image& current, const Match& settled);
PanelGaps detect_panels(const Frame& previous, const Frame& current, Margins fixed, int displacement);
bool body_matches(const Frame& previous, const Frame& current, Margins fixed, int displacement, PanelInsets insets);

// Keep the original strips for alignment and undo. Only preview and export apply the panels.
class ScrollPanels {
    struct Anchor {
        int x;
        int top;
        Image pixels;
        std::vector<uint32_t> fill;
        int card_top{};
        int confirmed_header{};
        std::optional<int> paint_height{};
    };
    struct Panel {
        std::shared_ptr<const Anchor> anchor;
        int first{};
        int end{};
        std::shared_ptr<const Image> head_pixels;
        int head_top{};
        std::optional<int> document_top{};
        bool keep_card_at_end{};
        std::optional<int> head_paint_height{};
        int footer{}; // First row of a previously verified stationary menu footer.
        struct Extension {
            Rect area{}; // Extra columns and the document rows beyond their first visible copy.
            int step{}; // A different displacement must confirm the first observation.
            std::shared_ptr<const std::vector<uint32_t>> fill{};
            uint64_t signature{}; // The stationary pixels before they were distributed across multiple strips.
        } extra{};
        Rect backdrop{}; // Document rows where the background moved with the article.
    };
    struct Candidate {
        PanelGap gap;
        Rect region;
        int anchor_top;
        Image pixels;
        std::vector<uint32_t> below;
    };

public:
    using Snapshot = std::array<Panel, 2>;
    // Screen rows immediately below the selection, when available.
    struct BoundaryRows {
        std::span<const uint32_t> previous, current;
        std::span<const uint32_t> original{}; // Extra verified directory rows below the previous selection.
        const ContextSample* prior{};
        const ContextRows* next{};
        std::optional<uint32_t> exposed_paper(int x, int columns) const;
    };
    struct Row {
        static constexpr int repeat = 8;
        int x{};
        std::span<const uint32_t> pixels;
        int pattern_width{};
        size_t width() const { return pattern_width ? static_cast<size_t>(pattern_width) : pixels.size(); }
        uint32_t operator[](size_t i) const { return pixels[pattern_width ? (x + i) % repeat : i]; }
    };
    using Rows = std::array<Row, 4>; // Original sidebars and the independently verified columns beside each one.

    Snapshot snapshot() const { return panels_; }
    void restore(Snapshot snapshot);
    void clear_candidates() { pending_ = {}; }
    void expose_footer_rows(int first, int end);
    std::optional<PanelInsets> wider_article(const ContextView& prior, const ContextRows& current, int dy) const;
    std::optional<ContextTravel> beside_fixed_pane(const ContextSample& previous, const ContextRows& incoming,
                                                   PanelInsets sides) const;
    void reveal_article(const ContextView& prior, const ContextRows& current, int dy);
    void before_footer(const Image& previous, const Image& current, Rect body, const PanelGaps& gaps,
                       int origin, int travel, const std::map<int, Image>& strips);
    void observe(const Frame& previous, const Frame& current, Margins fixed, const PanelGaps& gaps,
                 int previous_position, int position, Rect old_body, Rect body, const std::map<int, Image>& strips,
                 BoundaryRows boundary, int hidden_top = 0);
    std::optional<PanelInsets> context_insets(const Image& capture, Rect selection, int first) const;
    std::optional<ContextTravel> between_directories(const ContextView& previous, const ContextRows& current,
                                                      const MotionEvidence& motion, PanelInsets known) const;
    void observe_context(const Frame& previous, const Frame& current, Margins fixed, int previous_position, int position,
                         std::optional<int> new_head, const ContextTravel& travel, BoundaryRows boundary);
    std::optional<ContextTravel> clipped_header(const ContextView& previous, const ContextRows& incoming,
                                                 int dy, int fixed_top, bool& disputed) const;
    std::optional<ContextTravel> pinned_fling(const ContextView& previous, const ContextRows& incoming,
                                              const MotionEvidence& motion) const;
    std::optional<ContextTravel> released_directories(const ContextView& previous, const ContextRows& incoming,
                                                      int dy, bool leading) const;
    std::optional<ContextTravel> fixed_menu_footer(const ContextView& previous, const ContextRows& incoming, int dy) const;
    int confirmed_header(bool right) const {
        const auto& anchor = panels_[right ? 1 : 0].anchor;
        return anchor ? anchor->confirmed_header : 0;
    }
    PanelInsets insets(int width, int first, int end) const;
    PanelInsets repair_insets(int width, int first, int end) const;
    bool retains_button(const Image& previous, const Image& current, int strip_top, Rect body, Rect area) const;
    std::optional<Match> resume_sidebar(const Image& restored, const Image& current, int position,
                                        Margins fixed, int visible_top) const;
    Rows rows(int y, int body_top, const uint32_t* source = nullptr) const;
    std::optional<ContextTravel> moving_background(const ContextRows& previous, const ContextRows& current,
                                                   int position, Margins fixed, std::optional<int> proposed,
                                                   const Image* restored_sides = nullptr, Rect crop = {}) const;
    Image background_sides(const Image& frame, int position, size_t budget) const;
    void extend_background(int old_end, int new_end);
    Rows tail_fill(int last) const;
    size_t replaced_bytes(const Snapshot& old) const;

private:
    static void extend_side(Panel& panel, const Image& previous, const Image& current, Margins fixed,
                            const std::optional<PanelGap>& gap, int previous_position, int position,
                            Rect old_body, Rect body, const std::map<int, Image>& strips);
    static void remember_head(Panel& panel, const Image& previous, const Image& current, Rect area, int top,
                              std::span<const uint32_t> below, int covered = 0);

    Snapshot panels_;
    std::array<std::optional<Candidate>, 2> pending_;
};

} // namespace wsnip::scroll_detail
