#include "win/ocr_engine_options.hpp"

#include <algorithm>

namespace wsnip::win {
namespace {
constexpr std::array<std::wstring_view, static_cast<size_t>(OcrService::Count)> vendor_keys{
    L"baidu", L"tencent", L"youdao", L"custom",
};
constexpr std::array formula_vendors{
    std::pair{FormulaService::SimpleTex, std::wstring_view(L"simpletex")},
    std::pair{FormulaService::Mathpix, std::wstring_view(L"mathpix")},
};
} // namespace

bool valid_recognition_engine_key(std::wstring_view key, OcrMode mode) {
    if (key.empty()) return true;
    if (mode == OcrMode::Formula) {
        if (std::ranges::any_of(formula_vendors, [&](const auto& vendor) { return vendor.second == key; })) return true;
    } else if (std::ranges::find(vendor_keys, key) != vendor_keys.end()) return true;
    if (key.size() != ocr_engine_key_limit || key.front() != L'{' || key.back() != L'}' || key.find(L'\0') != key.npos) return false;
    GUID id{};
    return SUCCEEDED(CLSIDFromString(std::wstring(key).c_str(), &id));
}

std::array<const wchar_t*, 4> formula_wrap_labels(const Preferences& prefs) {
    return {prefs.label(L"纯 LaTeX", L"Raw LaTeX"), prefs.label(L"$ 行内 $", L"$ Inline $"),
            prefs.label(L"$$ 行间 $$", L"$$ Display $$"), prefs.label(L"\\[ 块级 \\]", L"\\[ Display \\]")};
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
        for (const auto& [service, key] : formula_vendors) {
            if (formula_service_configured(service)) options.push_back({std::wstring(key), formula_service_name(service), service});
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

VisionResult recognize_with_remote_engine(const RemoteOcrEngine& engine, const Image& image, OcrMode mode, std::stop_token stop) {
    if (const auto* model = std::get_if<TranslationProfile>(&engine)) return recognize_with_model(*model, image, mode, stop);
    if (const auto* formula = std::get_if<FormulaService>(&engine)) return recognize_with_formula_service(*formula, image, stop);
    return recognize_with_ocr_service(std::get<OcrServiceSelection>(engine), image, stop);
}

} // namespace wsnip::win
