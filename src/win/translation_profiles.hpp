#pragma once

#include "win/translation_service.hpp"

#include <optional>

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

// A missing value is the only case that should fall back to the old single-service settings.
std::optional<TranslationProfiles> load_translation_profiles();
bool save_translation_profiles(const TranslationProfiles& profiles);

} // namespace wsnip::win
