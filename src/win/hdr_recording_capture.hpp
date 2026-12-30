#pragma once

#include "core/hdr_tone_map.hpp"
#include "win/desktop_duplication.hpp"
#include "win/hdr_screen.hpp"

#include <memory>
#include <optional>
#include <string_view>

namespace wsnip::win {

struct MappedGraphicsFrame;

// Synchronous conversion. The caller may unmap the D3D surface as soon as this returns.
bool map_recording_frame(const ScrgbToneMapper& mapper, const MappedGraphicsFrame& frame, std::span<std::byte> pixels);

// The recording worker pulls at most one frame at a time from a capture
// process. That process owns the WGC session, including WinRT driver handles.
class HdrRecordingCapture {
public:
    HdrRecordingCapture();
    ~HdrRecordingCapture();

    bool open(const HdrDisplay& display, Rect region);
    DesktopDuplication::State sample(Image& image, DWORD wait_ms = 0, HANDLE canceled = nullptr);
    void discard_pending();

private:
    struct Stream;
    std::unique_ptr<Stream> stream_;
};

std::optional<int> run_hdr_recording_worker(std::wstring_view command_line) noexcept;

} // namespace wsnip::win
