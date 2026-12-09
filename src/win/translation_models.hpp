#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

inline constexpr size_t translation_model_count_limit = 1024;

bool valid_translation_model(TranslationProtocol protocol, std::wstring_view name);
ServiceUrl gemini_api_base(ServiceUrl url);

struct TranslationModelList {
    ServiceResult result;
    std::vector<std::wstring> models;
};

// An explicit settings action can discover models before the service is enabled or saved.
// An unsaved key, if present, is used for this request only.
TranslationModelList fetch_translation_models(const TranslationProfile& profile, std::wstring_view unsaved_key,
                                              std::stop_token stop);

} // namespace wsnip::win
