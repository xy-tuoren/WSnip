#pragma once

#include "win/graphics.hpp"

#include <vector>

namespace wsnip::win {

struct ControlCandidate {
    Rect bounds;
    size_t subtree_end;
};

struct WindowCandidate {
    HWND window{};
    Rect bounds;
    std::vector<ControlCandidate> controls;
    DWORD thread{}, process{};
};

Rect snap_native_control(const WindowCandidate& window, Point point);

Rect desktop_bounds();
Rect desktop_work_area();
Rect monitor_bounds(Point screen);
Rect work_area(Point screen);
int monitor_dpi(Point screen);
Rect centered_window_frame(Rect area, Point size, int target_dpi, int source_dpi = 96);
// Zero if the region has no single known display scale.
int capture_dpi(Rect region);
// Keeps one bitmap and its DCs for the lifetime of a region sampling session.
class ScreenGrabber {
public:
    explicit ScreenGrabber(Rect region);
    ~ScreenGrabber();
    ScreenGrabber(const ScreenGrabber&) = delete;
    ScreenGrabber& operator=(const ScreenGrabber&) = delete;
    bool ready() const { return bits_ && old_ && old_ != HGDI_ERROR; }
    bool sample();
    // Borrowed until the next sample. The DIB's fourth byte is unspecified.
    std::span<const uint32_t> bgrx() const;
    Image image() const;
    // For one-shot captures. A successful transfer detaches the DIB from its DC.
    Image take_image() &&;

private:
    Rect region_;
    HDC desktop_{};
    HDC context_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    void* bits_{};
    bool sampled_{};
};

Image capture_screen(Rect screen);
std::vector<WindowCandidate> capture_candidates(Rect screen);
bool qa_capture_allowed();
void set_excluded_from_capture(HWND hwnd);

} // namespace wsnip::win
