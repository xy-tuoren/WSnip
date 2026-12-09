#pragma once

#include <optional>
#include <string_view>

namespace wsnip::win {

// Dispatch the one-shot capture process before starting the tray application.
std::optional<int> run_capture_worker(std::wstring_view command_line) noexcept;

} // namespace wsnip::win
