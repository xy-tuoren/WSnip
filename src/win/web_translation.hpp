#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

BlockTranslation request_web_translation(const TranslationProfile& profile, const ServiceUrl& endpoint,
                                         std::span<const std::wstring> blocks, std::string_view from,
                                         std::string_view to, std::stop_token stop);

} // namespace wsnip::win
