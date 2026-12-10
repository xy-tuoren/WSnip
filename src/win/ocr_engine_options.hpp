#pragma once

#include "win/formula_service.hpp"
#include "win/ocr_service.hpp"
#include "win/preferences.hpp"

#include <variant>

namespace wsnip::win {

using RemoteOcrEngine = std::variant<TranslationProfile, FormulaService, OcrServiceSelection>;

struct OcrEngineOption {
    std::wstring key;
    std::wstring name;
    RemoteOcrEngine engine;
};

inline constexpr size_t ocr_engine_key_limit = 38;
bool valid_recognition_engine_key(std::wstring_view key, OcrMode mode);
std::array<const wchar_t*, 4> formula_wrap_labels(const Preferences& prefs);
std::vector<OcrEngineOption> ocr_engine_options(const Preferences& prefs, OcrMode mode);
VisionResult recognize_with_remote_engine(const RemoteOcrEngine& engine, const Image& image, OcrMode mode, std::stop_token stop);

} // namespace wsnip::win
