#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

struct TranslationSecret {
    std::wstring value;
    ~TranslationSecret() { SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }
};

std::wstring translation_endpoint_digest(const TranslationProfile& profile);
bool valid_translation_key(std::wstring_view key);
void load_translation_key(const TranslationProfile& profile, TranslationSecret& key);
bool add_model_auth_headers(const TranslationProfile& profile, std::wstring_view unsaved_key, TranslationSecret& headers);

} // namespace wsnip::win
