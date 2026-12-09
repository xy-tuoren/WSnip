#pragma once

#include "win/ocr_engine.hpp"
#include "win/translation_service.hpp"

namespace wsnip::win {

struct VisionResult {
    ServiceResult request;
    std::wstring text;
};

enum class UploadPng { Binary, Base64 };
std::string encode_recognition_png(const Image& image, UploadPng encoding, std::stop_token stop,
                                   DWORD byte_limit = 3 * 1024 * 1024, int long_edge = 2400);
VisionResult normalize_recognition_output(std::wstring text, OcrMode mode);
VisionResult recognize_with_model(const TranslationProfile& profile, const Image& image, OcrMode mode, std::stop_token stop);

} // namespace wsnip::win
