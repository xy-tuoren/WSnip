#pragma once

#include <optional>
#include <string_view>

namespace wsnip::win {

// Only executables that handle the worker command enable isolation.
void enable_ocr_worker();
std::optional<int> run_ocr_worker(std::wstring_view command_line) noexcept;

} // namespace wsnip::win
