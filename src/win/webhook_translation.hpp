#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

bool valid_webhook_options(const TranslationProfile& profile);
bool valid_webhook_template(const TranslationProfile& profile);
bool valid_webhook_credential(std::wstring_view credential);
BlockTranslation request_webhook(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                 std::span<const std::wstring> blocks, std::string_view from,
                                 std::string_view to, std::stop_token stop, std::wstring_view key);

} // namespace wsnip::win
