#pragma once

#include "core/image.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string_view>

namespace wsnip::win {

inline constexpr int recording_thumbnail_edge = 480;
Image read_recording_thumbnail(const std::filesystem::path& file, std::stop_token stop);
std::optional<int> run_recording_thumbnail_process(std::wstring_view command_line);

} // namespace wsnip::win
