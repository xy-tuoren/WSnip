#pragma once
#include <cstdio>

#include "core/scroll_context.hpp"
#include "core/scroll_panels.hpp"
#include "core/scroll_types.hpp"

#include <deque>
#include <map>

namespace wsnip {

struct ScrollPreview {
    Image image;
    Rect viewport;
    Point output_size;
    ScrollEdge last_extension{ScrollEdge::End};
    bool shows_extended_edge{};
    bool has_gap{};
};

// A viewport coordinate system anchored at the first frame. Rows can be added at either end.
// The caller serializes capture, ingest, and export. All dimensions use physical pixels.
class ScrollStitcher {
public:
    struct EdgeMark {
        ScrollEdge edge;
        int position;
        uint64_t revision;
        bool operator==(const EdgeMark&) const = default;
    };

    explicit ScrollStitcher(ScrollAxis axis = ScrollAxis::Vertical, int max_length = 24'000,
                            uint64_t max_pixels = 64ull * 1024 * 1024);
    ScrollStep ingest(Image frame);
    ScrollStep ingest_capture(Image frame, Rect selection_in_capture, Rect alignment = {});
    // A skipped idle capture supplies no alignment evidence, including after a lost overlap.
    std::optional<ScrollStep> observe_capture(Image frame, Rect selection_in_capture, bool user_scrolling,
                                              Rect alignment = {});
    bool needs_border_resample(const Image& frame, Rect selected) const;
    bool undo();
    bool can_undo() const { return !undo_.empty(); }
    bool needs_idle_capture() const { return !has_scrolled_; }
    int position() const { return position_; }
    int probe_first() const { return span_.first; }
    void probe_report() const {
        const auto sides = panels_.insets(width_, position_, position_ + height_);
        std::fprintf(stderr,"bounds=%d,%d panels=%d,%d fixed=%d,%d overlays=%zu hidden=%zu polarity=%d\n",
            span_.first, span_.last, sides.left, sides.right, fixed_.top, fixed_.bottom,
            floating_overlays_.size(), obscured_.size(), polarity_);
    }
    int viewport_length() const { return height_ - fixed_.top - fixed_.bottom; }
    int content_length() const { return height_ + span_.last - span_.first; }
    std::optional<EdgeMark> edge_mark(ScrollEdge edge) const;
    bool confirm_edge(EdgeMark mark);
    enum class EdgeCheck { Waiting, Reached, Stale };
    bool begin_edge_push(ScrollEdge edge);
    EdgeCheck check_edge_push();
    bool edge_push_pending() const { return edge_push_.has_value(); }
    void cancel_edge_push() { edge_push_.reset(); }
    std::optional<ScrollEdge> reached_edge() const;
    void reset_context();
    Point output_size() const;
    ScrollPreview preview(int cross_pixels, int along_pixels) const;
    Image finish() const;

private:
    using Frame = scroll_detail::Frame;
    using Margins = scroll_detail::Margins;
    struct Span { int first; int last; };
    struct HistoryMatch { std::optional<int> offset; bool unresolved{}; };
    struct UnplacedFrame { Frame frame; bool ambiguous{}; };
    // Body rows are local to the first detached frame. Their unknown page offset
    // never enters the position history or the automatic scroll controller.
    struct Fragment {
        Frame first;
        bool above;
        std::map<int, Image> strips;
        int tip{}, steps{};
        bool active{};
        Image separator;
    };
    struct UndoStep {
        Span span;
        scroll_detail::ScrollPanels::Snapshot panels;
        ScrollEdge edge;
        size_t retained_bytes{};
        Point picture_origin{};
        Image previous_picture{};
    };
    struct CapturedStrip { int offset; Rect added; };
    struct RepairFrame {
        const Frame& frame;
        int offset;
        Rect viewport;
        std::span<const Rect> overlays;
    };

    ScrollStep commit(Frame frame, int offset, const scroll_detail::Match* alignment = nullptr,
                      scroll_detail::ContextTravel* travel = nullptr, const Image* capture = nullptr);
    ScrollStep ingest_selection(Image pixels, const scroll_detail::ContextRows* band = nullptr);
    std::optional<int> continued_motion(const Image& pixels, const Image* capture, Rect alignment) const;
    std::optional<scroll_detail::ContextBarTravel> check_context(
        const Frame& current, const scroll_detail::ContextRows& band, const std::optional<scroll_detail::Match>& next,
        scroll_detail::PanelInsets insets, bool& conflicting) const;
    void configure_margins(Margins fixed);
    bool exceeds_limit(int offset) const;
    bool fits_output(int length) const;
    int main_length() const { return content_length() + reached_start_.extra.height() + reached_end_.extra.height(); }
    int output_length() const { return main_length() + fragment_length(); }
    int fragment_length() const;
    int fragment_begin() const;
    const uint32_t* fragment_row(int y) const;
    bool extend_fragment(const Frame& next, int dy);
    std::optional<ScrollStep> bridge_fragment(Frame& current);
    void note_edge_alignment(ScrollStep step);
    std::optional<EdgeMark> edge_mark(ScrollEdge edge, int slack) const;
    bool confirm_current_edge(ScrollEdge edge, int retreat, const scroll_detail::ContextSample* prior = nullptr);
    void trim_rebound(ScrollEdge edge);
    void restore_rebound_margin(const scroll_detail::ContextSample& settled, const scroll_detail::ContextSample& shifted);
    void retain_body_span();
    const uint32_t* body_row(int y) const;
    const uint32_t* output_row(int y) const;
    std::array<scroll_detail::ScrollPanels::Row, 2> output_panels(int y) const;
    void crop_body(int first, int end);
    static constexpr size_t undo_pixel_budget = 16 * 1024 * 1024;
    void repair_illustration(const Frame& frame, int offset, const scroll_detail::ContextTravel* travel,
                             const Image* capture, bool aligned);
    void repaint_illustration(Rect area, const Image& source, int source_top, int offset, bool keep_previous);
    void restore_illustration(const UndoStep& step);
    void repair_overlap(const Frame& current, int offset, int visible_top);
    void remember_strip(int offset, int top, int bottom);
    void repair_floating_overlays(const Frame& current, int offset, int visible_top);
    void fill_obscured(const RepairFrame& source, const RepairFrame& other);
    HistoryMatch find_revisit(const Frame& frame) const;
    Image known_frame(int offset) const;
    Rect viewport_in_output() const;

    struct IdleCapture { Image image; Rect selection; };
    std::optional<IdleCapture> idle_capture_;
    bool has_scrolled_{}; // Undoing to the start still preserves the original first viewport.
    ScrollAxis axis_;
    int max_length_;
    uint64_t max_pixels_;
    int width_{};
    int height_{};
    int position_{};
    int motion_{};
    int polarity_{};
    Margins fixed_;
    Span span_{};
    ScrollEdge last_extension_{ScrollEdge::End};
    std::map<int, Image> strips_;
    Image header_;
    Image footer_;
    scroll_detail::ScrollPanels panels_;
    std::deque<UndoStep> undo_;
    size_t undo_pixel_bytes_{};
    std::deque<CapturedStrip> recent_strips_;
    std::vector<Rect> floating_overlays_;
    std::vector<Rect> obscured_;
    int previous_visible_top_{};
    bool previous_is_reconstructed_{};
    std::optional<Frame> previous_;
    std::optional<UnplacedFrame> lost_;
    std::optional<Fragment> fragment_;
    std::optional<scroll_detail::ContextSample> context_, undo_context_;
    struct StickyContext {
        Image image;
        Rect alignment;
        int dy, seam;
        scroll_detail::PanelInsets panels;
        int header{}, rail{}; // Shared toolbar edge and the directories' measured partial movement.
    };
    std::optional<StickyContext> sticky_context_;
    void remember_sticky_context(Image& capture, const scroll_detail::ContextRows& band);
    std::optional<scroll_detail::ContextTravel> join_sticky_context(const scroll_detail::ContextRows& incoming) const;
    struct Reached { bool confirmed{}; Image extra; } reached_start_, reached_end_;
    struct EdgePush {
        EdgeMark start;
        int extent, opposite_extent;
        std::optional<uint64_t> settled_revision{};
        std::optional<scroll_detail::ContextSample> return_context{};
    };
    std::optional<EdgePush> edge_push_;
    std::optional<ScrollEdge> initial_edge_;
    uint64_t edge_revision_{};
    bool edge_aligned_{};
};

Image transpose(const Image& pixels);

} // namespace wsnip
