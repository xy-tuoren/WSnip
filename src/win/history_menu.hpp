#pragma once

#include "win/capture_history.hpp"
#include "win/preferences.hpp"

namespace wsnip::win {

class HistoryMenu {
public:
    static constexpr UINT open_folder = 250;
    static constexpr UINT clear_history = 251;
    static constexpr UINT toggle_history = 252;

    HistoryMenu(HMENU parent, CaptureHistory& history, const Preferences& prefs, int dpi);
    ~HistoryMenu();
    void open(HMENU menu);
    const CaptureEntry* selected(UINT command) const;

private:
    static constexpr UINT first_item = 260;

    CaptureHistory& history_;
    const Preferences& prefs_;
    int dpi_;
    HMENU submenu_{};
    bool filled_{};
    std::vector<CaptureEntry> entries_;
    std::array<HBITMAP, CaptureHistory::capacity> bitmaps_{};
};

} // namespace wsnip::win
