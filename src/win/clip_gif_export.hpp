#pragma once

#include "win/clip_export.hpp"

namespace wsnip::win {

HRESULT export_clip_gif(const std::filesystem::path& source, const std::filesystem::path& destination, RecordingFormat source_format,
                        std::span<ClipRange> ranges, std::stop_token stop, const ClipExportOptions& options);

} // namespace wsnip::win
