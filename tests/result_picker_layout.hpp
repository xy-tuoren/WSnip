#pragma once

#include "win/selection_view.hpp"

#include <commctrl.h>
#include <cstdio>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace wsnip::tests {

// Resizing many child controls sends repeated erase requests before the
// next WM_PAINT. They must not each redraw the entire results window.
inline void check_result_paint(HWND window) {
    RECT client{};
    win::BgraDib buffer;
    if (!GetClientRect(window, &client) || !buffer.resize({client.right, client.bottom}))
        throw std::runtime_error("Allocate a result window drawing surface");
    const auto dc = buffer.dc();
    const auto wp = reinterpret_cast<WPARAM>(dc);
    SendMessageW(window, WM_PRINTCLIENT, wp, PRF_CLIENT);
    const auto background = GetPixel(dc, 2, 2);
    const auto marker = background ^ 0x00ffffffu;
    if (background == CLR_INVALID || !SetPixelV(dc, 2, 2, marker) ||
        !SendMessageW(window, WM_ERASEBKGND, wp, 0) || GetPixel(dc, 2, 2) != marker)
        throw std::runtime_error("Defer background drawing until the client is painted");
    SendMessageW(window, WM_PRINTCLIENT, wp, PRF_CLIENT);
    if (GetPixel(dc, 2, 2) != background)
        throw std::runtime_error("Repaint the full result window background on request");
}

// Use the control's font and client area, independently of the layout code.
inline void check_picker_width(HWND combo, int dpi) {
    wchar_t value[512]{};
    const int length = GetWindowTextW(combo, value, static_cast<int>(std::size(value)));
    const auto dc = GetDC(combo);
    if (!dc) throw std::runtime_error("Measure the result picker in its own window");
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0)));
    SIZE size{};
    const bool measured = GetTextExtentPoint32W(dc, value, length, &size);
    if (old) SelectObject(dc, old);
    ReleaseDC(combo, dc);
    RECT box{};
    GetClientRect(combo, &box);
    const int required = size.cx + win::dip(9, dpi) + win::dip(24, dpi);
    if (!length || !measured || box.right < required) {
        std::fprintf(stderr, "Picker %d at %d DPI needs %d pixels, got %ld\n", GetDlgCtrlID(combo), dpi, required, box.right);
        throw std::runtime_error("Keep the selected language or service readable beside the arrow");
    }
}

inline void check_picker_tip(HWND panel, HWND combo) {
    HWND tips{};
    while ((tips = FindWindowExW(nullptr, tips, TOOLTIPS_CLASSW, nullptr)) && GetWindow(tips, GW_OWNER) != panel) {}
    if (!tips) throw std::runtime_error("Find the result window tooltips");
    wchar_t current[512]{}, label[512]{};
    TOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.hwnd = panel;
    tool.uId = reinterpret_cast<UINT_PTR>(combo);
    tool.uFlags = TTF_IDISHWND;
    tool.lpszText = label;
    SendMessageW(tips, TTM_GETTEXTW, std::size(label), reinterpret_cast<LPARAM>(&tool));
    if (!GetWindowTextW(combo, current, static_cast<int>(std::size(current))) || std::wstring_view(label) != current)
        throw std::runtime_error("Show the complete current picker value on hover");
}

} // namespace wsnip::tests
