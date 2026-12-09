#pragma once

#include "core/image.hpp"

#include <optional>
#include <stop_token>
#include <string_view>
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

// Dispatch the one-shot capture process before starting the tray application.
std::optional<int> run_window_capture_worker(std::wstring_view command_line) noexcept;

} // namespace wsnip::win
