#pragma once

#include "core/ocr.hpp"

#include <optional>
#include <span>

namespace wsnip {

struct OcrTableGap {
    size_t row;
    size_t column;
    Rect search_bounds;
};

struct OcrTable {
    std::vector<std::vector<std::wstring>> rows;
    std::vector<OcrTableGap> gaps;
};

enum class OcrTableFormat { Markdown, Tsv };

std::optional<OcrTable> extract_ocr_table(std::span<const OcrLine> lines);
std::wstring format_ocr_table(const OcrTable& table, OcrTableFormat format);

} // namespace wsnip
