#pragma once

#include "win/ocr_engine.hpp"
#include "win/preferences.hpp"

#include <optional>
#include <thread>

namespace wsnip::win {

inline constexpr UINT ocr_window_closed = WM_APP + 46;

class OcrWindow {
public:
    OcrWindow(HWND host, const Preferences& prefs);
    ~OcrWindow();
    bool open(Image image, Point anchor, bool alternate);
    bool route(MSG& message);
    HWND window() const { return window_; }

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR custom);
    LRESULT message(UINT message, WPARAM wp, LPARAM lp);
    void layout();
    void appearance();
    void focus();
    void show_review();
    void paint_preview();
    void select_line(Point cursor);
    void ready();
    void copy_result(bool selection);
    void close();
    void status(const wchar_t* zh, const wchar_t* en);

    HWND host_;
    const Preferences& prefs_;
    HWND window_{};
    HWND source_label_{};
    HWND preview_{};
    HWND text_label_{};
    HWND text_{};
    HWND status_{};
    HWND copy_{};
    HWND review_{};
    HWND close_{};
    HFONT font_{};
    HBRUSH background_{};
    HBRUSH field_{};
    Graphics graphics_;
    WindowSurface surface_;
    Palette palette_{};
    Image proxy_;
    Point source_size_;
    Rect drawn_;
    std::wstring recognized_;
    OcrResult result_;
    std::optional<size_t> active_line_;
    std::jthread worker_;
    int dpi_{96};
    bool review_long_{};
    bool reviewing_{};
    bool closing_{};
};

} // namespace wsnip::win
