#pragma once

#include "win/graphics.hpp"

#include <cstddef>
#include <functional>
#include <memory>

namespace wsnip::win {

struct MappedGraphicsFrame {
    Point size;
    std::span<const std::byte> bytes;
    size_t pitch;
};

// The mapped rows are valid only for the duration of this callback.
using FrameReader = std::function<bool(const MappedGraphicsFrame&)>;

// Own the frame pool and the cropped staging texture on the calling thread.
// A timed-out read is normal when the display is stationary.
class GraphicsCapture {
public:
    GraphicsCapture();
    ~GraphicsCapture();
    enum class State { Frame, Pending, Failed };

    bool open_window(HWND window, bool hdr);
    bool open_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size);
    State read(const FrameReader& reader, DWORD wait_ms);

private:
    struct Session;
    std::unique_ptr<Session> session_;
};

size_t capture_pixel_count(Rect bounds);
bool read_graphics_window(HWND window, bool hdr, ULONGLONG deadline, const FrameReader& read);
bool read_graphics_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size, ULONGLONG deadline,
                               const FrameReader& read);

} // namespace wsnip::win
