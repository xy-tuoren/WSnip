#pragma once

#include "win/preferences.hpp"

#include <initializer_list>
#include <optional>

namespace wsnip::win {

std::optional<int> result_font_zoom(const MSG& message);
int editor_line_height(HWND edit);
void update_editor_scrollbar(HWND edit);

class ResultEditorFont {
public:
    explicit ResultEditorFont(ResultWindowKind kind);
    ~ResultEditorFont();
    ResultEditorFont(const ResultEditorFont&) = delete;
    ResultEditorFont& operator=(const ResultEditorFont&) = delete;
    void apply(int dpi, std::initializer_list<HWND> edits);
    bool adjust(int step, int dpi, std::initializer_list<HWND> edits);

private:
    bool set_font(int size, int dpi, std::initializer_list<HWND> edits, bool remember);

    ResultWindowKind kind_;
    int size_;
    int pixel_height_{};
    HFONT font_{};
};

} // namespace wsnip::win
