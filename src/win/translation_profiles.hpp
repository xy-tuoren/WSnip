#pragma once

#include "win/translation_service.hpp"

#include <optional>
#include <span>

namespace wsnip::win {

inline constexpr size_t translation_service_limit = 8;
inline constexpr size_t translation_name_limit = 60;

struct NamedTranslationProfile {
    std::wstring name;
    TranslationProfile connection;
    const wchar_t* display_name(bool chinese) const {
        if (!name.empty()) return name.c_str();
        return chinese ? L"现有服务" : L"Existing service";
    }
};

struct TranslationProfiles {
    std::vector<NamedTranslationProfile> entries{{}};
    size_t primary{};
    const NamedTranslationProfile& default_service() const { return entries[primary]; }
};

using TranslationRequestUpdate = std::function<void(size_t, std::wstring_view, std::optional<TranslateResult>)>;
// A single request runs on the caller's worker. Multiple requests share its cancellation token.
void run_translation_requests(std::span<const NamedTranslationProfile> services, std::wstring_view text,
    std::wstring_view from, std::wstring_view to, TextTask task, std::stop_token stop, const TranslationRequestUpdate& update);

// A missing value is the only case that should fall back to the old single-service settings.
std::optional<TranslationProfiles> load_translation_profiles();
bool save_translation_profiles(const TranslationProfiles& profiles);

} // namespace wsnip::win
