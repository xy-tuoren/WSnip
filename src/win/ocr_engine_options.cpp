#include "win/ocr_engine_options.hpp"

#include <algorithm>

namespace wsnip::win {
namespace {
constexpr std::array<std::wstring_view, static_cast<size_t>(OcrService::Count)> vendor_keys{
    L"baidu", L"tencent", L"youdao", L"custom",
};
} // namespace

bool valid_default_ocr_engine_key(std::wstring_view key) {
    if (key.empty() || std::ranges::find(vendor_keys, key) != vendor_keys.end()) return true;
    if (key.size() != ocr_engine_key_limit || key.front() != L'{' || key.back() != L'}' || key.find(L'\0') != key.npos) return false;
    GUID id{};
    return SUCCEEDED(CLSIDFromString(std::wstring(key).c_str(), &id));
}

std::vector<OcrEngineOption> ocr_engine_options(const Preferences& prefs, OcrMode mode) {
    std::vector<OcrEngineOption> options;
    for (const auto& entry : prefs.translation_profiles.entries) {
        const auto& profile = entry.connection;
        if (!profile.enabled || !translation_uses_model(profile.protocol) || !valid_translation_profile(profile)) continue;
        wchar_t id[ocr_engine_key_limit + 1]{};
        if (!StringFromGUID2(profile.credential_scope, id, static_cast<int>(std::size(id)))) continue;
        options.push_back({id, std::wstring(prefs.label(L"模型 · ", L"Model · ")) + entry.display_name(prefs.chinese()), profile});
    }
    if (mode == OcrMode::Formula) {
        for (const auto service : {FormulaService::SimpleTex, FormulaService::Mathpix}) {
            if (formula_service_configured(service)) options.push_back({{}, formula_service_name(service), service});
        }
    } else {
        for (size_t i = 0; i < vendor_keys.size(); ++i) {
            const auto service = static_cast<OcrService>(i);
            if (const auto configured = configured_ocr_service(service))
                options.push_back({std::wstring(vendor_keys[i]), ocr_service_name(service, prefs.chinese()), *configured});
        }
    }
    return options;
}

} // namespace wsnip::win
