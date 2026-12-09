#pragma once

#include "core/image.hpp"
#include "core/ocr_table.hpp"

#include <stop_token>
#include <string_view>

namespace wsnip::win {

enum class OcrStatus { Complete, Unavailable, InputTooLarge, Failed, Canceled };

struct OcrResult {
    OcrStatus status{OcrStatus::Failed};
    std::vector<OcrLine> lines{};
    std::optional<OcrTable> table{};
};

// Calls the offline Windows OCR engine from a dedicated MTA worker.
OcrResult recognize_text(const Image& image, std::stop_token stop = {}, std::wstring_view language_tag = {});

} // namespace wsnip::win
