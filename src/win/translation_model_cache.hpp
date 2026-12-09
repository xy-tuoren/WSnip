#pragma once

#include "win/translation_models.hpp"

namespace wsnip::win {

// Keep model IDs out of the hot-path translation profile and portable preference backups.
std::vector<std::wstring> read_cached_translation_models(const TranslationProfile& profile);
bool store_cached_translation_models(const TranslationProfile& profile, std::span<const std::wstring> models);
void clear_cached_translation_models(const GUID& scope);

} // namespace wsnip::win
