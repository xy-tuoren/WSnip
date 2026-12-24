#pragma once

#include "win/ui_theme.hpp"

#include <string_view>

namespace wsnip::win {

// Loads Msftedit.dll on demand and returns MSFTEDIT_CLASS (or L"EDIT" fallback).
const wchar_t* result_richedit_class();
bool is_result_richedit(HWND control);
void attach_result_richedit(HWND control);

// Applies Dark / Light / High Contrast background, text color, and comfortable padding.
void style_result_richedit(HWND control, const UiTheme& theme, int dpi, bool on_card = false);

// Renders streaming-safe Markdown (headings, bold, bullets, inline/fenced code) into a RichEdit control
// while keeping ordinary plain text verbatim and preserving WM_GETFONT height for font-zoom sync.
void render_markdown_to_edit(HWND control, std::wstring_view raw_text, const UiTheme& theme, int dpi);

} // namespace wsnip::win
