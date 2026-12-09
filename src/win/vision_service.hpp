#pragma once

#include "win/ocr_engine.hpp"
#include "win/translation_service.hpp"

namespace wsnip::win {

struct VisionResult {
    TranslateResult request;
    std::wstring text;
};

VisionResult recognize_with_model(const TranslationProfile& profile, const Image& image, OcrMode mode, std::stop_token stop);

} // namespace wsnip::win
