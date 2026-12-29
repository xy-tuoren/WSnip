#pragma once

#include "win/selection_view.hpp"

#include <commctrl.h>
#include <cstdio>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace wsnip::tests {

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
