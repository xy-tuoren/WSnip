#pragma once

#include "win/capture_history.hpp"
#include "win/preferences.hpp"
#include "win/shelf_items.hpp"

#include <commctrl.h>
#include <functional>
#include <variant>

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
    using Item = std::variant<CaptureEntry, ShelfAttachment>;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK drop_target(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    bool controls();
    void layout();
    void refresh();
    void fonts();
    void appearance();
    void update_selection();
    const Item* selected_item() const;
    void command(Button button);
    void add_clipboard();
    void remove_selected();
    void begin_drag(int index);
    void context_menu(LPARAM position);
    void interaction_ended();
    void status(const wchar_t* zh, const wchar_t* en);
    int units(int dip_size) const;

    HWND host_;
    CaptureHistory& history_;
    const Preferences& prefs_;
    ShelfItems attachments_;
    Pin pin_;
    HWND window_{};
    HWND list_{};
    HWND status_{};
    std::array<HWND, 5> buttons_{};
    HIMAGELIST images_{};
    HFONT font_{};
    HBRUSH panel_{};
    Palette palette_{};
    std::vector<Item> entries_;
    int dpi_{96};
    bool stay_open_{};
    bool closing_{};
    bool refreshing_{};
    bool interacting_{};
};

} // namespace wsnip::win
