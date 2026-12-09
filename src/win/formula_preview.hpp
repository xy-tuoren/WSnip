#pragma once

#include "win/graphics.hpp"

#include <memory>

namespace wsnip::win {

class FormulaPreview {
public:
    FormulaPreview();
    ~FormulaPreview();
    bool attach(HWND window, const Graphics& graphics);
    void set_source(std::wstring_view source);
    void appearance(Palette palette, D2D1_COLOR_F background, int dpi);

private:
    struct Layout;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void paint();
    void update_scrollbars();
    void scroll(int axis, int action);

    HWND window_{};
    const Graphics* graphics_{};
    std::unique_ptr<Layout> layout_;
    WindowSurface surface_;
    Palette palette_{};
    D2D1_COLOR_F background_{};
    int dpi_{96};
    int wheel_remainder_{};
    bool sizing_{};
};

} // namespace wsnip::win
