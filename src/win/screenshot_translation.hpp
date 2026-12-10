#pragma once

#include "win/graphics.hpp"
#include "win/ocr_engine.hpp"
#include "win/translation_profiles.hpp"

namespace wsnip::win {

struct ScreenshotTextBlock {
    Rect bounds;
    int line_height;
    std::wstring text;
};

struct TranslationPatch {
    Rect bounds;
    Image pixels;
};

struct ScreenshotTranslationProgress {
    size_t completed{}, total{};
    std::vector<TranslationPatch> patches;
    bool reset{};
};

using ScreenshotTranslationUpdate = std::function<void(ScreenshotTranslationProgress)>;

struct ScreenshotTranslation {
    OcrStatus ocr{OcrStatus::Failed};
    TranslateResult service;
    size_t block_count{};
    std::wstring text;
    std::vector<TranslationPatch> patches;
    OcrResult source;
    bool used_backup{};
};

struct ScreenshotTranslationReview {
    OcrResult source;
    std::wstring translated;
    GUID service{};
    std::wstring service_name;
    int target{};
    std::wstring style{};
};

std::vector<ScreenshotTextBlock> screenshot_text_blocks(std::span<const OcrLine> lines, Rect image_bounds);
std::vector<TranslationPatch> render_translation_patches(const Image& image, std::span<const ScreenshotTextBlock> blocks,
    std::span<const std::wstring> translations, std::stop_token stop = {});
void apply_translation_patches(Image& image, std::span<const TranslationPatch> patches);
ScreenshotTranslation translate_screenshot(const Image& image, const NamedTranslationProfile& service,
    const NamedTranslationProfile* backup, std::wstring_view ocr_language, int target_choice, std::stop_token stop,
    const ScreenshotTranslationUpdate& update = {}, std::wstring_view style = {});

} // namespace wsnip::win
