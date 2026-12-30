#include "win/result_editor_font.hpp"

#include "win/selection_view.hpp"

#include <algorithm>

namespace wsnip::win {

std::optional<int> result_font_zoom(const MSG& message) {
    if (message.message != WM_KEYDOWN || GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return std::nullopt;
    switch (message.wParam) {
    case VK_OEM_PLUS: case VK_ADD: return 1;
    case VK_OEM_MINUS: case VK_SUBTRACT: return -1;
    case '0': case VK_NUMPAD0: return 0;
    default: return std::nullopt;
    }
}

int editor_line_height(HWND edit) {
    const auto dc = GetDC(edit);
    if (!dc) return 0;
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0)));
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    if (old) SelectObject(dc, old);
    ReleaseDC(edit, dc);
    return metrics.tmHeight;
}

void update_editor_scrollbar(HWND edit) {
    if (!edit) return;
    // Unlike the RichEdit result, a standard multiline EDIT keeps an empty scroll gutter.
    // Measure wrapped lines using the edit's current font and formatting rectangle.
    const auto lines = SendMessageW(edit, EM_GETLINECOUNT, 0, 0);
    bool needs_scroll = false;
    if (lines > 1) {
        RECT area{};
        SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&area));
        const auto line = editor_line_height(edit);
        if (line <= 0 || area.bottom <= area.top) return;
        needs_scroll = lines > (area.bottom - area.top) / line;
    }
    const bool visible = (GetWindowLongPtrW(edit, GWL_STYLE) & WS_VSCROLL) != 0;
    if (visible != needs_scroll) ShowScrollBar(edit, SB_VERT, needs_scroll);
}

ResultEditorFont::ResultEditorFont(ResultWindowKind kind) : kind_(kind), size_(result_editor_font_size(kind)) {}

ResultEditorFont::~ResultEditorFont() {
    if (font_) DeleteObject(font_);
}

void ResultEditorFont::apply(int dpi, std::initializer_list<HWND> edits) {
    set_font(size_, dpi, edits, false);
}

bool ResultEditorFont::adjust(int step, int dpi, std::initializer_list<HWND> edits) {
    const int requested = step == 0 ? default_result_editor_size :
        std::clamp(size_ + step, min_result_editor_size, max_result_editor_size(kind_));
    return requested == size_ || set_font(requested, dpi, edits, true);
}

bool ResultEditorFont::set_font(int size, int dpi, std::initializer_list<HWND> edits, bool remember) {
    const int height = dip(size, dpi);
    HFONT updated = font_;
    if (!font_ || height != pixel_height_) {
        const wchar_t* family = kind_ == ResultWindowKind::Formula ? L"Consolas" : L"Segoe UI";
        updated = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
        if (!updated) return false;
    }
    if (remember && !set_result_editor_font_size(kind_, size)) {
        if (updated != font_) DeleteObject(updated);
        return false;
    }
    for (const auto edit : edits) {
        if (edit && reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0)) != updated)
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(updated), TRUE);
    }
    if (font_ && updated != font_) DeleteObject(font_);
    font_ = updated;
    pixel_height_ = height;
    size_ = size;
    return true;
}

} // namespace wsnip::win
