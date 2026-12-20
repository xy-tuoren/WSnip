#pragma once

#include "win/ui_theme.hpp"

namespace wsnip::win {

class BriefNotice {
public:
    BriefNotice() = default;
    ~BriefNotice() { close(); }
    BriefNotice(const BriefNotice&) = delete;
    BriefNotice& operator=(const BriefNotice&) = delete;
    void present(const wchar_t* text, Point anchor, Appearance appearance, int tenths, SurfaceStyle surface = SurfaceStyle::Classic);
    void close();
    bool visible() const { return window_ != nullptr; }

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);

    HWND window_{};
};

} // namespace wsnip::win
