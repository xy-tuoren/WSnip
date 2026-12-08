#pragma once

#include "core/clip_timeline.hpp"
#include "win/clip_reader.hpp"

namespace wsnip::win {

// S_OK copies the compressed samples unchanged. S_FALSE asks the caller
// to replace the staging file with an exact decode/encode export.
HRESULT try_remux_mp4(const std::filesystem::path& source, const std::filesystem::path& staging,
                      ClipRange range, std::stop_token stop = {});

} // namespace wsnip::win
