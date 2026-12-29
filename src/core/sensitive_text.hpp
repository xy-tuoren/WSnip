#pragma once

#include "core/ocr.hpp"

#include <span>
#include <stop_token>

namespace wsnip {

OcrTile redaction_detail_tile(OcrTile tile, int engine_limit);
std::vector<OcrTile> redaction_field_tiles(std::span<const OcrLine> lines, Rect selection, int engine_limit,
                                           OcrPixels pixels = {}, std::stop_token stop = {});
std::vector<Rect> sensitive_text_boxes(std::span<const OcrLine> lines, Rect image,
                                       std::stop_token stop = {}, OcrPixels pixels = {});

} // namespace wsnip
