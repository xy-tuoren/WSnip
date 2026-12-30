#pragma once

#include "core/geometry.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wsnip {

enum class OcrPresentation { Automatic, Copy, Review };
enum class OcrTextFlow { Lines, Paragraphs };

struct OcrAutoReview {
    static constexpr int line_limit = 200;
    static constexpr int character_limit = 10'000;
    int max_silent_lines{15};
    int max_silent_characters{300};
    bool open_on_table{true};
    bool open_on_large_region{true};
    bool operator==(const OcrAutoReview&) const = default;
};

struct OcrReviewDecision {
    bool opens_review{};
    bool review_result{};
};

// Non-owning view over tightly packed physical pixels, including mapped worker input.
struct OcrPixels {
    int width{};
    int height{};
    const uint32_t* data{};

    Rect bounds() const { return {0, 0, width, height}; }
    const uint32_t* row(int y) const { return data + static_cast<size_t>(y) * width; }
    static int gray(uint32_t pixel) {
        const auto b = pixel & 255u, g = (pixel >> 8) & 255u, r = (pixel >> 16) & 255u;
        return static_cast<int>(std::min(255u, 255u - (pixel >> 24) + ((77 * r + 150 * g + 29 * b + 128) >> 8)));
    }
};

Rect ocr_ink_bounds(OcrPixels image, Rect search);

struct OcrTile {
    Rect sample;
    Rect owned;
    Point raster;
    int border;
};

struct OcrWord {
    Rect bounds;
    std::wstring text;
};

struct OcrLine {
    Rect bounds;
    std::wstring text;
    std::vector<OcrWord> words{};
};

std::vector<OcrTile> plan_ocr_tiles(Point image, int engine_limit);
Rect ocr_preview_region(Point image, Point viewport, Point center);
Rect ocr_word_bounds(const OcrTile& tile, float x, float y, float width, float height);
bool ocr_paragraph_continues(Rect previous, Rect next);
std::wstring normalize_ocr_line_text(std::wstring_view text);
std::wstring_view ocr_soft_line_separator(wchar_t previous, wchar_t next);
std::wstring join_ocr_lines(std::span<const OcrLine> lines, OcrTextFlow flow = OcrTextFlow::Lines,
                            std::vector<size_t>* line_offsets = nullptr);
std::wstring merge_ocr_transcript(std::wstring_view transcript);
struct OcrSourceCounts {
    size_t lines{};
    size_t characters{};
};
OcrSourceCounts ocr_source_counts(std::wstring_view draft);
OcrReviewDecision review_ocr(OcrPresentation presentation, Point image, int image_dpi, Point monitor, int monitor_dpi,
                             bool scrolling_capture, bool alternate, const OcrAutoReview& policy);
bool ocr_result_needs_review(std::span<const OcrLine> lines, bool has_table, const OcrAutoReview& policy);
bool ocr_transcript_needs_review(std::wstring_view text, const OcrAutoReview& policy);

} // namespace wsnip
