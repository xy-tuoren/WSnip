#pragma once

#include "core/image.hpp"

#include <optional>
#include <stop_token>
#include <windows.h>

namespace wsnip::win {

struct WindowCaptureTarget {
    HWND window{};
    DWORD thread{};
    DWORD process{};
};

struct IsolatedWindow {
    Image image;
    Rect bounds;
};

// Call off the UI thread. Returns one live frame and its physical desktop bounds.
// Failure or cancellation leaves the caller's frozen desktop capture available.
std::optional<IsolatedWindow> capture_isolated_window(WindowCaptureTarget target, std::stop_token stop);

} // namespace wsnip::win
