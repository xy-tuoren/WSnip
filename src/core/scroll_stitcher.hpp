#pragma once

#include "core/scroll_motion.hpp"
#include "core/scroll_panels.hpp"
#include "core/scroll_types.hpp"

#include <algorithm>
#include <deque>
#include <map>

namespace wsnip {

struct ScrollPreview {
    Image image;
    Rect viewport;
    Point output_size;
    ScrollEdge last_extension{ScrollEdge::End};
    bool shows_extended_edge{};
    int gap_count{};
};

// Optional storage for one large export. A positive batch size opts in.
// prepare() makes [first, end) rows (horizontal: columns) writable and
// returns the base of the whole image. Only finish() transfers ownership.
class ScrollOutputBuffer {
public:
    virtual ~ScrollOutputBuffer() = default;
    virtual int begin(Point size, ScrollAxis axis) = 0;
    virtual uint32_t* prepare(int first, int end) = 0;
    virtual Image finish() = 0;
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
    bool needs_border_resample(const Image& frame, Rect selected, bool first_after_wheel = false) const;
    bool mixed_scroll_positions(const Image& frame, Rect selected) const;
    // A sticky pane and a partially presented frame can look alike. Only
    // request a short second look, never reject this frame indefinitely.
    bool uncertain_edge_frame(const Image& frame, Rect selected) const;
    struct CaptureReference { const Image* image{}; bool transposed{}; };
    // Borrow until the next mutation. A match can skip processing this
    // sample, including allocation of a full-sized copy of the desktop.
    CaptureReference capture_reference(Rect selected) const;
    bool undo();
    bool can_undo() const { return !undo_.empty(); }
    bool needs_idle_capture() const { return !has_scrolled_; }
    int position() const { return position_; }
    int viewport_length() const { return height_ - fixed_.top - fixed_.bottom; }
    int content_length() const { return height_ + span_.last - span_.first; }
    // A two-row bridge can replace a divider without changing either size or position.
    uint64_t fragment_revision() const { return fragment_ ? fragment_->revision : 0; }
    std::optional<EdgeMark> edge_mark(ScrollEdge edge) const;
    bool confirm_edge(EdgeMark mark);
    enum class EdgeCheck { Waiting, Reached, Stale };
    bool begin_edge_push(ScrollEdge edge);
    bool renew_edge_push(ScrollEdge edge);
    std::optional<ScrollEdge> begin_visual_rebound();
    EdgeCheck check_edge_push();
    bool edge_return_pending() const;
    bool edge_push_pending() const { return edge_push_.has_value(); }
    void cancel_edge_push();
    std::optional<ScrollEdge> reached_edge() const;
    void reset_context();
    Point output_size() const;
    ScrollPreview preview(int cross_pixels, int along_pixels) const;
    Image finish() const;
    // Finish a session, releasing the original pixels as the output is assembled.
    Image take_output(ScrollOutputBuffer* buffer = nullptr);

private:
    using Frame = scroll_detail::Frame;
    using Margins = scroll_detail::Margins;
    struct Span { int first; int last; };
    struct HistoryMatch { std::optional<int> offset; bool unresolved{}; };
    struct UnplacedFrame { Frame frame; bool ambiguous{}; };
    // Body rows are local to the first detached frame. Their unknown page offset
    // never enters the position history or the automatic scroll controller.
    struct Fragment {
        std::map<int, Image> strips;
        std::vector<uint64_t> marks;
        int tip{}, steps{}, start{};
        uint64_t order{};
        // A verified connection replaces the divider with either previously
        // unseen rows (positive) or a shared overlap (negative).
        std::optional<int> joined;
        Image bridge;
        int link() const { return joined ? std::max(0, *joined) : 2; }
        int trim() const { return joined ? std::max(0, -*joined) : 0; }
        int length() const { return link() + static_cast<int>(marks.size()) - trim(); }
        const uint32_t* row(int y) const;
        std::span<const uint64_t> viewport(int y, int body) const;
        bool matches(int from, const Image& image, Rect band, int dy) const;
        void append(const Image& image, Rect band, int dy, std::span<const uint64_t> keys);
    };
    struct FragmentSide {
        std::deque<Fragment> parts; // closest to farthest, independent of scroll direction
        int length{};
        void layout();
        size_t locate(int distance) const;
    };
    struct FragmentChain {
        struct Focus { bool above; int distance; };
        FragmentSide upper, lower;
        std::optional<Fragment> candidate;
        std::optional<Focus> focus;
        std::optional<bool> following;
        uint64_t sequence{}, revision{};
        Image separator;
        FragmentSide& side(bool above) { return above ? upper : lower; }
        const FragmentSide& side(bool above) const { return above ? upper : lower; }
    };
    struct VisibleSuffix {
        int rows{};
        scroll_detail::PanelInsets panels{};
        std::optional<int> directory_end{};
    };
    struct UndoStep {
        Span span;
        scroll_detail::ScrollPanels::Snapshot panels;
        ScrollEdge edge;
        int previous_visible_top{};
        size_t retained_bytes{};
        Point picture_origin{};
        Image previous_picture{};
        Image previous_header{}, previous_footer{};
        int detached_rule{};
        enum class Footer { None, AlreadyVisible, NewlyVisible } footer{};
        Rect corner_notice{};
        VisibleSuffix suffix{};
    };
    struct CapturedStrip { int offset; Rect added; };
    struct RepairFrame {
        const Frame& frame;
        int offset;
        Rect viewport;
        std::span<const Rect> overlays;
    };

    ScrollStep commit(Frame frame, int offset, const scroll_detail::Match* alignment = nullptr,
                      scroll_detail::ContextTravel* travel = nullptr, const scroll_detail::ContextRows* band = nullptr,
                      int previous_extra = 0);
    // Reuse the measurement for this capture only. An unresolved toolbar
    // can need the same evidence after the selection fails to align.
    struct ContextProbe {
        const scroll_detail::ContextRows& band;
        scroll_detail::MotionEvidence motion{};
        bool partial_previous{};
    };
    ScrollStep ingest_selection(Image pixels, ContextProbe* probe = nullptr);
    std::optional<ScrollStep> dismiss_notice(Frame& current, const Image& prior, const Image& next, Rect selected);
    std::optional<ScrollStep> follow_notice(Frame& current, const std::optional<scroll_detail::Match>& normal);
    std::optional<Rect> notice_patch(const Image& next, Rect box, int top, int advance, int crop_top = 0) const;
    std::optional<ScrollStep> follow_cropped_notice(Frame& current, const scroll_detail::ContextRows& incoming,
                                                  const std::optional<scroll_detail::Match>& normal);
    ScrollStep ingest_view(Image pixels, bool whole);
    bool repair_delayed_edge(Image& capture, Image& pixels, Rect selected);
    std::optional<int> repair_delayed_side(const Image& image);
    void repair_shifted_tile(const Image& latest, Rect crop);
    void repair_corner_text(Rect tile, const scroll_detail::ContextSample& prior,
                            const scroll_detail::ContextSample& settled, const Image& latest);
    std::optional<int> continued_motion(const Image& pixels, const Image* capture, Rect alignment) const;
    std::optional<scroll_detail::ContextBarTravel> check_context(
        const Frame& current, ContextProbe& probe, const std::optional<scroll_detail::Match>& next,
        scroll_detail::PanelInsets insets, bool& conflicting) const;
    void configure_margins(Margins fixed);
    std::optional<ScrollStep> follow_banner(Frame& frame, const scroll_detail::ContextRows& band,
                                            const std::optional<scroll_detail::Match>& candidate,
                                            scroll_detail::PanelInsets panels);
    int banner_card_prefix(const scroll_detail::ContextRows& a, const scroll_detail::ContextRows& b,
                           Rect side, uint32_t paper) const;
    std::optional<ScrollStep> attach_footer(Frame& frame, const scroll_detail::ContextRows* band,
                                            const std::optional<scroll_detail::Match>& candidate);
    bool settle_footer(Image& frame);
    void refresh_footer(const Image& frame, UndoStep& undo);
    void account_latest_undo();
    void limit_undo();
    void settle_rebound_bar(ScrollEdge edge);
    void restore_bars(UndoStep& saved);
    bool exceeds_limit(int offset) const;
    bool fits_output(int length) const;
    int main_length() const { return content_length() + reached_start_.extra.height() + reached_end_.extra.height(); }
    int output_length() const { return main_length() + fragment_length(); }
    int fragment_length() const { return fragment_ ? fragment_->upper.length + fragment_->lower.length : 0; }
    int fragment_length(bool above) const { return fragment_ ? fragment_->side(above).length : 0; }
    int main_row_index(int y) const;
    FragmentChain::Focus fragment_location(int y) const;
    const uint32_t* fragment_row(int y) const;
    void retire_fragment(int y, const uint32_t* row);
    void leave_fragment(bool following);
    void undo_fragment();
    std::optional<ScrollStep> extend_fragment(const Frame& next, int dy);
    std::optional<ScrollStep> bridge_fragment(Frame& current);
    ScrollStep connect_fragments(Frame& current, bool above, size_t index, int inner_step, int outer_step);
    void attach_fragment(Fragment& part, bool above);
    void note_edge_alignment(ScrollStep step);
    int edge_allowance() const;
    bool push_body_changed() const;
    void remember_scrollbar(const Frame& frame, int offset);
    bool clipped_by_scrollbar(const Frame& frame, const scroll_detail::Match& match) const;
    bool visual_rebound_matches() const;
    std::optional<EdgeMark> edge_mark(ScrollEdge edge, int slack) const;
    bool confirm_current_edge(ScrollEdge edge, int retreat, const scroll_detail::ContextSample* prior = nullptr);
    void trim_rebound(ScrollEdge edge);
    void restore_rebound_margin(const Image& settled, const Image& shifted, int first_row, int offset, int shift);
    void retain_body_span();
    const uint32_t* body_row(int y) const;
    const uint32_t* output_row(int y) const;
    template<class Copied> Image render(Copied copied, ScrollOutputBuffer* buffer) const;
    scroll_detail::ScrollPanels::Rows output_panels(int y, const uint32_t* source) const;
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
    int footer_rule_{}; // Opaque part of a footer that appeared after the first step.
    scroll_detail::ScrollPanels panels_;
    std::deque<UndoStep> undo_;
    size_t undo_pixel_bytes_{};
    std::deque<CapturedStrip> recent_strips_;
    std::vector<Rect> floating_overlays_;
    std::vector<Rect> obscured_;
    int previous_visible_top_{};
    bool previous_is_reconstructed_{};
    Image restored_sides_; // Last verified screen columns while undo reassembles the document.
    std::optional<Frame> previous_;
    std::optional<UnplacedFrame> lost_;
    std::optional<FragmentChain> fragment_;
    std::optional<scroll_detail::ContextSample> context_, undo_context_;
    struct RemovedView { Image image; Rect selection; VisibleSuffix suffix; };
    std::optional<RemovedView> removed_view_;
    void retain_removed_view(const UndoStep& step);
    std::optional<scroll_detail::ContextTravel> repeated_view(const Image& capture, Rect selected);
    bool whole_view_{}; // The selected viewport is the capture itself. No second image is retained.
    bool patterned_window_{}; // A whole-tile step can still need alignment to the first frame.
    Rect corner_notice_{}; // Stable screen area rechecked on every new frame.
    struct ScrollbarEdge {
        ScrollEdge edge;
        int prior, peak;
        int rail, inset, length, movement;
    };
    std::optional<ScrollbarEdge> scrollbar_edge_;
    struct SidebarFling {
        scroll_detail::SidebarMotion first;
        Rect alignment;
        Image previous, gap;
        int distance{}, shift{};
        uint32_t paper{};
    };
    std::optional<SidebarFling> sidebar_fling_;
    std::optional<scroll_detail::ContextTravel> past_sidebar(const scroll_detail::ContextView& prior,
        const scroll_detail::ContextRows& next, scroll_detail::PanelInsets sides) const;
    bool retain_sidebar_fling(Image* capture, Rect alignment);
    std::optional<scroll_detail::ContextTravel> join_sidebar_fling(const scroll_detail::ContextRows& next);
    struct StickyContext {
        Image image;
        Rect alignment;
        int dy, seam;
        scroll_detail::PanelInsets panels;
        int header{}, rail{}; // A new header may settle alone or travel with both directories.
    };
    std::optional<StickyContext> sticky_context_;
    void remember_sticky_context(Image& capture, const ContextProbe& probe);
    std::optional<scroll_detail::ContextTravel> join_sticky_context(const scroll_detail::ContextRows& incoming) const;
    struct Reached { bool confirmed{}; Image extra; } reached_start_, reached_end_;
    struct EdgePush {
        EdgeMark start;
        int extent, opposite_extent;
        std::optional<uint64_t> settled_revision{};
        std::optional<scroll_detail::ContextSample> return_context{};
        std::vector<std::array<uint32_t, scroll_detail::bands>> rows{};
        Margins fixed{};
        bool visual{};
        std::vector<int> prior_extents{};
    };
    std::optional<EdgePush> edge_push_;
    std::optional<ScrollEdge> initial_edge_;
    uint64_t edge_revision_{};
    bool edge_aligned_{};
};

Image transpose(const Image& pixels);

} // namespace wsnip
