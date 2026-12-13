#pragma once

#include "core/image.hpp"

#include <optional>

namespace wsnip::scroll_detail {

constexpr int bands = 16;
constexpr int min_displacement_overlap = 20;
struct Band {
    uint32_t hash{};
    uint16_t mean{};
    uint16_t range{};
};
using Fingerprint = std::array<Band, bands>;

struct Frame {
    explicit Frame(Image pixels);
    // The entire overlap must have been checked pixel-for-pixel.
    Frame(Image pixels, const Frame& previous, int verified_step);
    Image image;
    std::vector<Fingerprint> rows;
    bool reflowed{}; // A track change was verified against this locked article.

private:
    void sample(int top, int end);
};

struct Margins {
    int top{};
    int bottom{};
};

// Inclusive range of possible pixel boundaries between a sidebar and the scrolling body.
struct PanelGap {
    int first, last;
    bool tentative{}; // Only a subsequent, fully stationary observation can confirm the boundary.
    int verified_travel{}; // Measured before the toolbar and both directories stopped together.
};
using PanelGaps = std::array<std::optional<PanelGap>, 2>;

// Solid colors observed beyond a short crop when a button covers the margin.
using PanelColors = std::array<std::optional<uint32_t>, 2>;

struct PanelInsets {
    int left{};
    int right{};
};

struct Match {
    int displacement{};
    Margins fixed;
    PanelGaps panels;
    int overlap_top{};  // First verified row in the frame farther down the page.
    int incoming_top{}; // First visible body row in the incoming frame.
    bool stationary_page{}; // The surrounding article holds still while an embedded object changes.

    Margins clean_margins() const { return {std::max(fixed.top, overlap_top), fixed.bottom}; }
};

int scrollbar_start(int width);
unsigned document_bands(int width, PanelInsets insets);
Margins stationary_margins(const Frame& a, const Frame& b);
Rect revealed_header_rows(const Frame& old, const Frame& incoming, const Match& match, PanelInsets panels);
bool verify_local_changes(const Frame& a, const Frame& b, Margins fixed, int dy, unsigned document,
                          std::span<const Rect> overlays);
std::optional<Match> match(const Frame& anchor, const Frame& incoming, Margins locked, int predicted,
                           bool detect_fixed, PanelInsets insets = {}, std::span<const Rect> overlays = {});
std::optional<int> infer_blank_displacement(const Frame& anchor, const Frame& incoming, Margins locked, int predicted,
                                            PanelInsets insets, bool continuing);
void clean_scrollbar(uint32_t* stored, const uint32_t* incoming, int width, int& polarity);

} // namespace wsnip::scroll_detail
