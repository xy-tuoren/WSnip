#pragma once

#include "win/clip_export.hpp"

namespace wsnip::win {

inline constexpr int64_t max_mp4_to_gif_duration = 60 * media_second;
inline constexpr HRESULT gif_duration_limit_exceeded = MAKE_HRESULT(SEVERITY_ERROR, FACILITY_ITF, 0x201);

HRESULT export_clip_gif(const std::filesystem::path& source, const std::filesystem::path& destination, RecordingFormat source_format,
                        std::span<ClipRange> ranges, std::stop_token stop, const ClipExportOptions& options);

} // namespace wsnip::win
