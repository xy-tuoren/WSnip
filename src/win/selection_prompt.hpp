#pragma once

#include "win/msaa_properties.hpp"
#include "win/selection_app.hpp"
#include "win/ui_theme.hpp"

namespace wsnip::win {

// One translation window, one immutable source application. No foreground lookup in button actions.
class SelectionPrompt {
public:
    enum Control : int { Manage = 420, Toggle, Dismiss, Title, Detail };
    enum class Action { Ignored, Changed, SaveFailed };
    struct Layout { int source_bottom{}, result_bottom{}, status_left{}, missing_height{}; };

    SelectionPrompt() = default;
    SelectionPrompt(const SelectionPrompt&) = delete;
    SelectionPrompt& operator=(const SelectionPrompt&) = delete;
    ~SelectionPrompt();
    bool bind(HWND parent, HWND source, SelectionApp app, bool restored_menu_text, bool chinese);
    void reset();
    bool active() const { return parent_ != nullptr; }
    bool expanded() const { return active() && expanded_; }
    void collapse();
    Action click(HWND button, bool available);
    Layout layout(Rect text, Rect status, int second, bool parallel, bool feedback, int dpi, int minimum_text_height);
    void paint(HDC dc, const UiTheme& theme, UiControlPainter& painter) const;
    bool draw_button(const NMCUSTOMDRAW& draw, const UiTheme& theme, UiControlPainter& painter) const;
    bool on_card(HWND control) const { return active() && (control == title_ || control == detail_); }
    bool detail(HWND control) const { return active() && control == detail_; }

private:
    void fonts(int dpi);
    void describe(HWND button, const std::wstring& text);
    void tooltip(HWND button, const std::wstring& text);
    HWND parent_{}, title_{}, detail_{}, manage_{}, toggle_{}, dismiss_{}, tips_{};
    HICON icon_{};
    HFONT heading_{}, action_font_{}, small_{};
    ComPtr<IAccPropServices> accessibility_;
    SelectionApp app_;
    std::array<std::wstring, 5> tip_text_;
    bool chinese_{}, enabled_{}, expanded_{}, undo_{}, first_{}, pending_offer_{}, embedded_{};
    int dpi_{};
    Rect banner_{}, icon_box_{};
};

} // namespace wsnip::win
