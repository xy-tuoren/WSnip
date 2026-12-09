#pragma once

#include "win/translation_service.hpp"

namespace wsnip::win {

BlockTranslation translate_offline(std::span<const std::wstring> blocks, std::wstring_view from,
                                   std::wstring_view to, std::stop_token stop);

} // namespace wsnip::win
