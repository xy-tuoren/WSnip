#pragma once

#include "core/geometry.hpp"

#include <string>
#include <vector>

namespace wsnip {

enum class OcrPresentation { Automatic, Copy, Review };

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
std::wstring join_ocr_lines(const std::vector<OcrLine>& lines);
bool review_ocr(OcrPresentation presentation, Point image, Point monitor, bool alternate);

} // namespace wsnip
