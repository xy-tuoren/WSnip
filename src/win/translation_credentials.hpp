#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

struct TranslationSecret {
    std::wstring value;
    ~TranslationSecret() { SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t)); }
};

std::wstring translation_endpoint_digest(const TranslationProfile& profile);
bool valid_translation_key(std::wstring_view key);
// A missing credential is a successful read with an empty result.
bool load_translation_key(const TranslationProfile& profile, TranslationSecret& key);

enum class ModelAccess { Ready, RequiresKey, NeedsTest, CredentialsUnavailable };
enum class ModelRequest { Content, ListModels };
std::wstring keyless_model_check(const TranslationProfile& profile);
ModelAccess model_access(const TranslationProfile& profile, std::wstring_view unsaved_key = {});
bool add_model_auth_headers(const TranslationProfile& profile, std::wstring_view unsaved_key, TranslationSecret& headers,
                            ModelRequest request = ModelRequest::Content);

} // namespace wsnip::win
