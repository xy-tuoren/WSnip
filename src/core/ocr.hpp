#pragma once

#include "core/geometry.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wsnip {

enum class OcrPresentation { Automatic, Copy, Review };
enum class OcrTextFlow { Lines, Paragraphs };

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
std::wstring_view ocr_soft_line_separator(wchar_t previous, wchar_t next);
std::wstring join_ocr_lines(std::span<const OcrLine> lines, OcrTextFlow flow = OcrTextFlow::Lines,
                            std::vector<size_t>* line_offsets = nullptr);
std::wstring merge_ocr_transcript(std::wstring_view transcript);
bool review_ocr(OcrPresentation presentation, Point image, Point monitor, bool alternate);

} // namespace wsnip
