#pragma once

#include <string>
#include <string_view>

namespace wsnip {

std::wstring merge_translation_lines(std::wstring_view text);
std::wstring split_code_identifiers(std::wstring_view text);

} // namespace wsnip
