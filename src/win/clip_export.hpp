#pragma once

#include "core/clip_timeline.hpp"
#include "win/clip_reader.hpp"

namespace wsnip::win {

enum class ClipGifQuality { Compact, Balanced, Crisp };

struct ClipExportOptions {
    std::optional<Rect> crop;
    std::optional<RecordingFormat> output_format;
    std::optional<ClipGifQuality> gif_quality;
    bool mute_audio{};
    ClipSpeed speed{ClipSpeed::Normal};

    bool operator==(const ClipExportOptions&) const = default;
};

// Saves to a temporary file in the destination directory and installs it
// after the codec closes. Cancellation preserves both input and destination.
HRESULT export_clip(const std::filesystem::path& source, const std::filesystem::path& destination,
                    RecordingFormat format, std::span<const ClipRange> ranges, int64_t duration,
                    std::stop_token stop = {}, ClipExportOptions options = {});

inline HRESULT export_clip(const std::filesystem::path& source, const std::filesystem::path& destination,
                           RecordingFormat format, ClipRange range, int64_t duration, std::stop_token stop = {},
                           ClipExportOptions options = {}) {
    return export_clip(source, destination, format, std::span(&range, 1), duration, stop, options);
}

} // namespace wsnip::win
