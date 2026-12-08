#pragma once

#include "core/clip_timeline.hpp"
#include "win/clip_reader.hpp"

#include <mfmediaengine.h>

namespace wsnip::win {

inline constexpr UINT clip_playback_event = WM_APP + 35;

class ClipPlayback {
public:
    ~ClipPlayback();
    bool open(HWND controller, HWND viewport, const std::filesystem::path& path);
    bool play() const;
    void pause() const;
    void mute(bool enabled) const;
    bool set_speed(ClipSpeed speed) const;
    bool seek(int64_t time) const;
    int64_t position() const;
    void resize(Rect viewport, const MFVideoNormalizedRect* crop = nullptr) const;

private:
    MediaRuntime runtime_;
    ComPtr<IMFMediaEngineNotify> events_;
    ComPtr<IMFMediaEngine> engine_;
};

} // namespace wsnip::win
