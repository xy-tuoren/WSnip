#pragma once

#include "core/scroll_match.hpp"
#include "core/scroll_types.hpp"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace wsnip {

// Swap axes without reversing the scrolling direction, including on negative-coordinate monitors.
constexpr Rect scroll_axes(Rect box, ScrollAxis axis) {
    return axis == ScrollAxis::Horizontal ? Rect{box.top, box.left, box.bottom, box.right} : box;
}

// Screen coordinates in physical pixels. Grow only along the scrolling axis.
Rect scroll_context_capture(Rect selection, Rect client_on_monitor, int dpi, ScrollAxis axis = ScrollAxis::Vertical);

// Capture to the visible client edges, but only use the regular band for alignment.
struct ScrollCapturePlan {
    Rect extent;
    Rect alignment;
    bool operator==(const ScrollCapturePlan&) const = default;
};
ScrollCapturePlan scroll_capture_plan(Rect selection, Rect client, int dpi, ScrollAxis axis);

namespace scroll_detail {
struct GutterSeed;
struct MotionEvidence;

// Each immutable capture owns up to four sets of row keys. A different
// alignment band or a newly discovered sidebar requires a different set.
struct ContextKeyCache {
    static constexpr int max_rows = 4096;
    struct Entry { Rect area; std::vector<uint64_t> rows; };
    std::array<Entry, 4> entries{};
    size_t next{};
    // The current viewport can be compared with several successive
    // candidates. Keep only its most recent alignment band, at most 512 KiB.
    struct MotionRows {
        Rect band{};
        std::vector<std::array<uint64_t, bands>> marks;
        unsigned lanes{};
    };
    MotionRows motion{};
};

// Borrow contiguous rows only for the duration of a match. Neither the previous
// nor the incoming frame needs a second pixel buffer for the alignment band.
struct ContextRows {
    const Image& source;
    int top, count;
    ContextKeyCache* cache{};
    ContextRows(const Image& image) : source(image), top(0), count(image.height()) {}
    ContextRows(const Image& image, Rect band, ContextKeyCache* index = nullptr)
        : source(image), top(band.top), count(band.height()), cache(index) {}
    Rect source_band() const { return {0, top, width(), top + count}; }
    int width() const { return source.width(); }
    int height() const { return count; }
    Rect bounds() const { return {0, 0, width(), count}; }
    const uint32_t* row(int y) const { return source.row(y + top); }
    Image crop(Rect area) const { return source.crop(intersect(area, bounds()).offset(0, top)); }
};

struct ContextView {
    ContextRows image;
    Rect selection;
    int position{};
    PanelInsets gutters{};
    const GutterSeed* seed{};
    Rect moving_rows{}, edge_body{};
};

struct ContextSample {
    Image image;
    Rect selection;
    int position{};
    PanelInsets gutters{};
    std::shared_ptr<const GutterSeed> seed{};
    Rect moving_rows{}; // Selection and the surrounding rows verified at this geometry.
    Rect edge_body{}; // Body witnessed at the last displacement, excluding fixed side panels.
    mutable ContextKeyCache keys{};
    struct BlankRun { Rect band{}; int distance{}; bool confirmed{}; };
    BlankRun blank{};

    ContextView view(Rect band) const {
        const auto local = [band](Rect area) { return intersect(area, band).offset(0, -band.top); };
        return {{image, band, &keys}, local(selection), position, gutters, seed.get(), local(moving_rows), local(edge_body)};
    }
    ContextView view() const { return view(image.bounds()); }
};

struct ContextTravel {
    int dy;
    PanelInsets panels;
    Image gap; // Rows strictly between two disjoint selections in document order.
    Image extension; // Complete added rows for a tiled background or an obstructed crop.
    PanelInsets gutters{};
    bool original_phase{};
    PanelColors background{};
    Rect illustration{}; // Verified changes relative to the incoming selection, including any gap.
    bool use_previous_picture{}; // The new frame clips the inner edge of the image.
    std::array<std::optional<int>, 2> directory_heads{}; // Page rows where previously fixed directories begin.
    struct Header {
        int top{}, travel{}, covered{}, original_rows{};
    } header{}; // Divider in the alignment band, directory travel, covered prefix and available original rows.
    int panel_footer{}; // First stationary row of a menu footer relative to the selection.
    int extension_top{}; // First row in the incoming selection represented by a prepended extension.
    bool moving_background{}; // A verified page raster shows through both stationary directories.
    bool visible_suffix{}; // The selection alone contains all new rows below a verified shadow.
    Rect corner_patch{}; // Newly visible article and the single terminal copy of a corner notice.
    std::optional<int> directory_start{}; // Retain the full original menu above this point on a prepend.
    std::optional<int> directory_end{}; // First uncovered page row when a single menu scrolls off a banner.
    int directory_prefix{}; // Preceding gap covered by a newly confirmed stationary card.
};

Image context_gap(const ContextRows& anchor, const ContextRows& incoming, Rect body, int dy, int earlier_end);
void append_below_header(Image& target, int offset, const ContextRows& prior, const ContextRows& current,
                         Rect crop, int header, int distance);
std::vector<uint64_t> context_landmarks(const ContextRows& image, Rect body);
Margins label_search_insets(const ContextRows& first, const ContextRows& next, Rect selection);
struct DirectoryProbe {
    std::optional<uint32_t>* background{};
    bool trim_blank{};
    bool clipped_by_banner{};
};
int stationary_width(const ContextRows& anchor, const ContextRows& incoming, int top, int end, int limit, bool right);
std::optional<int> fixed_directory(const ContextRows& anchor, const ContextRows& incoming, Rect selected,
                                   int top, int end, int known, bool right, DirectoryProbe options = {});
std::optional<int> column_displacement(const ContextRows& a, const ContextRows& b, int left, int right,
                                       int first_row, int minimum = 12, int tolerance = 0);
bool moving_article_sides(const ContextRows& a, const ContextRows& b, int left, int right, int top, int dy,
                          int minimum = 12);
bool rounded_article(const ContextRows& upper, const ContextRows& lower, Rect overlap, int step);
std::optional<ContextTravel> highlighted_directories(const ContextView& previous, const ContextRows& incoming,
                                                      int dy, int fixed_top);
std::optional<ContextTravel> shadowed_window_travel(const ContextView& prior, const ContextRows& next, int dy,
                                                     PanelInsets known, bool extends, const Image* pending);
std::optional<ContextTravel> shaded_panel_travel(const ContextView& prior, const ContextRows& next,
                                                  const MotionEvidence& motion, PanelInsets known, bool extends);
int stationary_label_extent(const ContextRows& first, const ContextRows& next, Rect selected, int top, int bottom,
                            int known, bool right);
bool link_highlight_changed(const ContextRows& first, const ContextRows& next, Rect area);
bool settled_new_header(const ContextRows& middle, const ContextRows& last, const MotionEvidence& motion,
                        int header, int available);
std::optional<Match> new_header_above_selection(const ContextView& previous, const ContextRows& incoming,
                                               const MotionEvidence& motion);
std::optional<Match> late_header_match(const ContextRows& anchor, const ContextRows& incoming,
                                      const MotionEvidence* measured = nullptr);
bool repeated_margin_edges(const ContextRows& anchor, const ContextRows& incoming, Rect selection, int dy);
std::optional<ContextTravel> verified_margin_travel(const ContextView& previous, const ContextRows& incoming,
                                                      const MotionEvidence& motion);
int outer_bar(const ContextRows& anchor, const ContextRows& incoming, const MotionEvidence& motion,
              PanelInsets panels, int available, bool bottom);
Rect article_between_bars(const ContextView& previous, const ContextRows& next, int dy,
                          Rect covered = {}, bool returning = false);
std::optional<ContextTravel> past_outer_bar(const ContextView& previous, const ContextRows& next,
                                            const MotionEvidence& motion, PanelInsets panels);
std::optional<ContextTravel> past_shaded_bar(const ContextView& previous, const ContextRows& next,
                                             const MotionEvidence& motion, PanelInsets panels);
std::optional<ContextTravel> fixed_panel_travel(const ContextView& previous, const ContextRows& incoming, PanelInsets panels);
std::optional<ContextTravel> context_travel(const ContextView& previous, const ContextRows& incoming,
                                            PanelInsets known = {}, bool first_move = false);
std::optional<ContextTravel> measured_travel(const ContextView& previous, const ContextRows& incoming,
                                             const MotionEvidence& motion, PanelInsets known, Margins fixed);
bool context_rejects_step(const ContextView& previous, const ContextRows& incoming, int proposed,
                          const ContextSample* prior, bool recovering, PanelInsets insets = {});
struct ContextBarTravel {
    Margins fixed;
    ContextTravel travel;
};

std::optional<ContextBarTravel> context_bar_travel(const ContextView& previous, const ContextRows& incoming, Margins fixed,
                                                   bool detect_fixed, std::optional<int> proposed, bool& conflicting);
Rect moving_context_rows(const ContextView& previous, const ContextRows& incoming, int dy, PanelInsets excluded,
                         Rect exact_band = {});
bool context_body_changed(const Image& previous, const Image& incoming, Rect body);
} // namespace scroll_detail
} // namespace wsnip
