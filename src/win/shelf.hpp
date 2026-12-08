#pragma once

#include "win/capture_history.hpp"
#include "win/preferences.hpp"

#include <commctrl.h>
#include <functional>

namespace wsnip::win {

inline constexpr UINT shelf_closed = WM_APP + 40;

class Shelf {
public:
    using Pin = std::function<void(Image)>;

    Shelf(HWND host, CaptureHistory& history, const Preferences& prefs, Pin pin);
    ~Shelf();
    bool open();
    bool route(MSG& msg);
    HWND window() const { return window_; }
    void close();

private:
    enum Button : UINT { Add = 200, Copy, PinImage, StayOpen, Close };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    bool controls();
    void layout();
    void refresh();
    void fonts();
    void appearance();
    void update_selection();
    void command(Button button);
    void status(const wchar_t* zh, const wchar_t* en);
    int units(int dip_size) const;

    HWND host_;
    CaptureHistory& history_;
    const Preferences& prefs_;
    Pin pin_;
    HWND window_{};
    HWND list_{};
    HWND status_{};
    std::array<HWND, 5> buttons_{};
    HIMAGELIST images_{};
    HFONT font_{};
    HBRUSH panel_{};
    Palette palette_{};
    std::vector<CaptureEntry> entries_;
    int dpi_{96};
    bool stay_open_{};
    bool closing_{};
    bool refreshing_{};
};

} // namespace wsnip::win
