#pragma once

#include "core/ocr.hpp"

#include <span>
#include <stop_token>

namespace wsnip {

std::vector<Rect> sensitive_text_boxes(std::span<const OcrLine> lines, Rect image, std::stop_token stop = {});

} // namespace wsnip
