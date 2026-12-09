#pragma once

#include "win/graphics.hpp"

namespace wsnip::win {

class BriefNotice {
public:
    BriefNotice() = default;
    ~BriefNotice() { close(); }
    BriefNotice(const BriefNotice&) = delete;
    BriefNotice& operator=(const BriefNotice&) = delete;
    void present(const wchar_t* text, Point anchor, Appearance appearance, int tenths);
    void close();
    bool visible() const { return window_ != nullptr; }

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    void paint(HWND window);

    HWND window_{};
    HFONT font_{};
    Palette palette_{};
};

} // namespace wsnip::win
