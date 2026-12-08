#pragma once

#include "win/clip_reader.hpp"

namespace wsnip::win {

struct ClipRange {
    int64_t start{};
    int64_t end{};
};

// Saves to a temporary file in the destination directory and installs it
// after the codec closes. Cancellation preserves both input and destination.
HRESULT export_clip(const std::filesystem::path& source, const std::filesystem::path& destination,
                    RecordingFormat format, ClipRange range, int64_t duration, std::stop_token stop = {});

} // namespace wsnip::win
