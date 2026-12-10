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
bool valid_default_ocr_engine_key(std::wstring_view key);
std::vector<OcrEngineOption> ocr_engine_options(const Preferences& prefs, OcrMode mode);

} // namespace wsnip::win
