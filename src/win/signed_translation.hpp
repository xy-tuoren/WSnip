#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

std::wstring_view signed_translation_endpoint(const TranslationProfile& profile);
bool valid_translation_app_id(std::wstring_view id);
BlockTranslation request_signed_translation(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                             std::wstring_view secret, std::span<const std::wstring> blocks,
                                             std::wstring_view from, std::wstring_view to, std::stop_token stop);

} // namespace wsnip::win
