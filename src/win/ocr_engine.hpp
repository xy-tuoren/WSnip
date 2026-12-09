#pragma once

#include "core/image.hpp"
#include "core/ocr_table.hpp"

#include <stop_token>
#include <string_view>

namespace wsnip::win {

enum class OcrMode { Text, Formula };
enum class OcrStatus { Complete, Unavailable, InputTooLarge, Failed, Canceled };

struct OcrResult {
    OcrStatus status{OcrStatus::Failed};
    std::vector<OcrLine> lines{};
    std::optional<OcrTable> table{};
};

// Calls the offline Windows OCR engine from a dedicated MTA worker.
OcrResult recognize_text(const Image& image, std::stop_token stop = {}, std::wstring_view language_tag = {});

OcrResult recognize_image_words(const Image& image, std::stop_token stop = {}, std::wstring_view language_tag = {});

OcrResult recognize_formula(const Image& image, std::stop_token stop = {}, std::wstring_view language_tag = {});

struct SensitiveScanResult {
    OcrStatus status{OcrStatus::Failed};
    std::vector<Rect> boxes;
};

// Returned bounds use the original image's physical-pixel coordinates.
SensitiveScanResult scan_sensitive_text(const Image& image, Rect selection, std::stop_token stop = {},
                                        std::wstring_view language_tag = {});

} // namespace wsnip::win
