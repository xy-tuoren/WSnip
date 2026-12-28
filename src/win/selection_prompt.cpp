#include "win/selection_prompt.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <utility>

namespace wsnip::win {
namespace {
void place_control(HWND control, Rect frame) {
    SetWindowPos(control, nullptr, frame.left, frame.top, std::max(1, frame.width()), std::max(1, frame.height()),
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
}

std::wstring button_text(std::wstring_view text) {
    std::wstring escaped;
    for (const auto c : text) {
        if (c == L'&') escaped += c;
        escaped += c;
    }
    return escaped;
}

int text_width(HDC dc, HFONT font, std::wstring_view text) {
    const auto old = SelectObject(dc, font);
    SIZE measured{};
    GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &measured);
    SelectObject(dc, old);
    return measured.cx;
}

int wrapped_height(HDC dc, HFONT font, const std::wstring& text, int width) {
    const auto old = SelectObject(dc, font);
    RECT bounds{0, 0, width, 0};
    DrawTextW(dc, text.c_str(), -1, &bounds, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    return static_cast<int>(bounds.bottom);
}

HICON source_icon(HWND window) {
    DWORD_PTR raw{};
    if (window) {
        SendMessageTimeoutW(window, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 60, &raw);
        if (!raw) raw = GetClassLongPtrW(window, GCLP_HICONSM);
        if (!raw) raw = GetClassLongPtrW(window, GCLP_HICON);
    }
    return CopyIcon(raw ? reinterpret_cast<HICON>(raw) : LoadIconW(nullptr, IDI_APPLICATION));
}
} // namespace

SelectionPrompt::~SelectionPrompt() { reset(); }

void SelectionPrompt::reset() {
    if (tips_ && IsWindow(tips_)) DestroyWindow(tips_);
    tips_ = nullptr;
    for (const auto control : {manage_, toggle_, dismiss_, title_, detail_}) {
        if (!control || !IsWindow(control) || GetParent(control) != parent_) continue;
        if (accessibility_) accessibility_->ClearHwndProps(control, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
        DestroyWindow(control);
    }
    parent_ = manage_ = toggle_ = dismiss_ = title_ = detail_ = nullptr;
    accessibility_.Reset();
    if (icon_) DestroyIcon(std::exchange(icon_, nullptr));
    if (heading_) DeleteObject(std::exchange(heading_, nullptr));
    if (action_font_) DeleteObject(std::exchange(action_font_, nullptr));
    if (small_) DeleteObject(std::exchange(small_, nullptr));
    app_ = {};
    tip_text_ = {};
    banner_ = icon_box_ = {};
    dpi_ = 0;
    expanded_ = enabled_ = first_ = pending_offer_ = undo_ = false;
}

void SelectionPrompt::describe(HWND button, const std::wstring& text) {
    if (accessibility_) accessibility_->SetHwndPropStr(button, msaa::client_id, CHILDID_SELF, msaa::name, text.c_str());
}

void SelectionPrompt::tooltip(HWND button, const std::wstring& text) {
    if (!tips_) return;
    const auto index = GetDlgCtrlID(button) - Manage;
    if (index < 0 || static_cast<size_t>(index) >= tip_text_.size()) return;
    auto& stable = tip_text_[index];
    if (stable == text) return;
    TOOLINFOW tool{};
    tool.cbSize = sizeof(tool);
    tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tool.hwnd = parent_;
    tool.uId = reinterpret_cast<UINT_PTR>(button);
    SendMessageW(tips_, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    stable = text;
    tool.lpszText = stable.data();
    SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
}

bool SelectionPrompt::bind(HWND parent, HWND source, SelectionApp app, bool restored_menu_text, bool chinese) {
    reset();
    const auto rule = selection_rule(app);
    if (!(GetWindowLongPtrW(parent, GWL_STYLE) & WS_VISIBLE) || IsIconic(parent) || app.name.empty() ||
        (!restored_menu_text && rule != SelectionRule::Enabled)) return false;
    app_ = std::move(app);
    chinese_ = chinese;
    parent_ = parent;
    enabled_ = rule == SelectionRule::Enabled;
    const auto child = [parent](Control id, const wchar_t* text, bool button) {
        return CreateWindowExW(0, button ? L"BUTTON" : L"STATIC", text,
            WS_CHILD | (button ? WS_TABSTOP | BS_PUSHBUTTON : SS_LEFT | SS_NOPREFIX),
            0, 0, 1, 1, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    };
    manage_ = child(Manage, L"", true);
    title_ = child(Title, L"", false);
    detail_ = child(Detail, chinese ? L"读不到选文时会临时复制，可能误复制图片、表格或留下剪贴板记录。"
        : L"If the selection is unavailable, a temporary copy may include images or tables and stay in clipboard history.", false);
    toggle_ = child(Toggle, L"", true);
    dismiss_ = child(Dismiss, L"×", true);
    if (!manage_ || !title_ || !detail_ || !toggle_ || !dismiss_) { reset(); return false; }

    msaa::create(accessibility_.GetAddressOf());
    icon_ = source_icon(source);
    tips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                            parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto management = chinese_ ? L"管理 " + app_.name + L" 的增强划词" : L"Manage enhanced selection for " + app_.name;
    tooltip(manage_, management);
    // Commit the one-time suggestion only after the entire warning fits in the visible window.
    pending_offer_ = first_ = expanded_ = restored_menu_text && rule == SelectionRule::Unknown;
    return true;
}

void SelectionPrompt::collapse() {
    expanded_ = first_ = pending_offer_ = undo_ = false;
}

SelectionPrompt::Action SelectionPrompt::click(HWND button, bool available) {
    if (!active() || !button || !(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE) ||
        !(GetWindowLongPtrW(parent_, GWL_STYLE) & WS_VISIBLE) || IsIconic(parent_) || !IsWindowEnabled(button))
        return Action::Ignored;
    if (button != manage_ && button != toggle_ && button != dismiss_) return Action::Ignored;
    if (!available) { reset(); return Action::Changed; }
    if (button == dismiss_) collapse();
    else if (button == manage_) {
        enabled_ = selection_rule(app_) == SelectionRule::Enabled;
        expanded_ = true;
        first_ = undo_ = false;
    } else {
        if (!set_selection_rule(app_, !enabled_)) return Action::SaveFailed;
        enabled_ = !enabled_;
        expanded_ = undo_ = enabled_;
        first_ = false;
    }
    return Action::Changed;
}

void SelectionPrompt::fonts(int dpi) {
    if (dpi_ == dpi) return;
    dpi_ = dpi;
    const auto make = [dpi](int size, int weight) {
        return CreateFontW(-dip(size, dpi), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    const auto heading = make(13, FW_SEMIBOLD);
    const auto action = make(12, FW_SEMIBOLD);
    const auto detail_font = make(12, FW_NORMAL);
    for (auto control : {title_, dismiss_}) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(heading), TRUE);
    SendMessageW(toggle_, WM_SETFONT, reinterpret_cast<WPARAM>(action), TRUE);
    for (auto control : {manage_, detail_}) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(detail_font), TRUE);
    if (heading_) DeleteObject(heading_);
    if (action_font_) DeleteObject(action_font_);
    if (small_) DeleteObject(small_);
    heading_ = heading;
    action_font_ = action;
    small_ = detail_font;
}

SelectionPrompt::Layout SelectionPrompt::layout(Rect text, Rect status, int second, bool parallel, bool feedback, int dpi,
                                                int minimum_text_height) {
    Layout result{text.bottom, text.bottom, status.left};
    if (!parent_ || text.empty() || status.empty()) return result;
    fonts(dpi);
    const auto u = [dpi](int n) { return dip(n, dpi); };
    const auto dc = GetDC(parent_);
    if (!dc) return result;
    struct Release { HWND window; HDC dc; ~Release() { ReleaseDC(window, dc); } } release{parent_, dc};
    banner_ = icon_box_ = {};
    const auto enabled_text = chinese_ ? L"已为 " + app_.name + L" 开启增强划词" : L"Enhanced selection is on for " + app_.name;
    if (!expanded_) {
        for (auto control : {title_, detail_, toggle_, dismiss_}) ShowWindow(control, SW_HIDE);
        if (feedback) { ShowWindow(manage_, SW_HIDE); return result; }
        const auto full = app_.name + (chinese_ ? (enabled_ ? L" · 增强划词已开启" : L" · 增强划词…")
                                              : (enabled_ ? L" · Enhanced selection on" : L" · Enhanced selection…"));
        const std::wstring caption = text_width(dc, small_, full) + u(22) <= status.width() - u(78) ? full :
            (chinese_ ? L"增强划词" : L"Enhanced selection");
        const int width = std::min(status.width(), text_width(dc, small_, caption) + u(22));
        SetWindowTextW(manage_, button_text(caption).c_str());
        describe(manage_, enabled_ ? enabled_text : chinese_ ? L"管理 " + app_.name + L" 的增强划词" :
                                                           L"Manage enhanced selection for " + app_.name);
        place_control(manage_, {status.left, status.top + u(2), status.left + width, status.bottom - u(2)});
        result.status_left = std::min(status.right, status.left + width + u(6));
        return result;
    }

    ShowWindow(manage_, SW_HIDE);
    const auto enable_text = chinese_ ? L"仅为 " + app_.name + L" 开启" : L"Enable for " + app_.name + L" only";
    const std::wstring off = undo_ ? (chinese_ ? L"撤销" : L"Undo") : (chinese_ ? L"关闭增强划词" : L"Turn off");
    const int icon_size = icon_ ? u(enabled_ ? 18 : 24) : 0;
    const int inset = u(10) + (icon_ ? icon_size + u(6) : 0);
    const int action_height = u(enabled_ ? 24 : 30);
    const int close_size = u(24);
    const int top_pad = u(enabled_ ? 6 : 9);
    wchar_t warning[256]{};
    GetWindowTextW(detail_, warning, static_cast<int>(std::size(warning)));
    std::wstring title, action;
    int button_width{}, title_width{}, title_height{}, detail_height{}, row_height{};
    const auto calculate = [&](int width) {
        const int available = std::max(1, width - inset - close_size - u(8) - 2 * u(6));
        const bool named_button = text_width(dc, action_font_, enable_text) + u(22) <= available - u(112);
        action = enabled_ ? off : named_button ? enable_text : chinese_ ? L"仅为此应用开启" : L"Enable for this app";
        button_width = std::min(available, text_width(dc, action_font_, action) + u(20));
        title_width = std::max(1, available - button_width);
        const auto label = [&](const std::wstring& name) -> std::wstring {
            if (enabled_) return chinese_ ? L"已为 " + name + L" 开启增强划词" : L"Enhanced selection is on for " + name;
            if (named_button) return chinese_ ? L"选中文字时自动显示工具条" : L"Show the toolbar when you select text";
            return chinese_ ? L"在 " + name + L" 中自动显示划词工具条？" : L"Show the selection toolbar in " + name + L"?";
        };
        auto name = app_.name;
        // Win32 Static does not break long executable names. Keep the exact name in the tooltip and MSAA.
        const int name_width = title_width - u(4) -
            (!enabled_ && !chinese_ ? text_width(dc, heading_, L"?") : 0);
        if (text_width(dc, heading_, name) > name_width) {
            while (!name.empty() && text_width(dc, heading_, name + L"…") > name_width) name.pop_back();
            if (!name.empty() && name.back() >= 0xd800 && name.back() <= 0xdbff) name.pop_back();
            name += L"…";
        }
        title = label(name);
        if (!enabled_ && named_button && text_width(dc, heading_, title) > title_width) {
            title = chinese_ ? L"选中文字时\r\n自动显示工具条" : L"Show the toolbar\r\nwhen you select text";
        }
        title_height = wrapped_height(dc, heading_, title, title_width) + u(2);
        row_height = std::max(action_height, title_height);
        detail_height = enabled_ ? 0 : wrapped_height(dc, small_, warning, width - u(24)) + u(2);
        return top_pad + row_height + detail_height + u(enabled_ ? 6 : 15);
    };
    embedded_ = !parallel && text.right - second >= u(345);
    int height = embedded_ ? calculate(text.right - second) : 0;
    if (embedded_ && (text.height() - height - u(5) < minimum_text_height || title_height > u(54))) embedded_ = false;
    if (!embedded_) height = calculate(text.width());
    result.missing_height = std::max(0, minimum_text_height + height + u(embedded_ ? 5 : 10) - text.height());
    if (result.missing_height) return result;
    if (pending_offer_) {
        pending_offer_ = false;
        first_ = take_selection_suggestion(app_);
        if (!first_ && selection_rule(app_) == SelectionRule::Enabled) {
            enabled_ = true;
            collapse();
            return layout(text, status, second, parallel, feedback, dpi, minimum_text_height);
        }
    }
    const auto dismiss = first_ ? (chinese_ ? L"不再提示" : L"Don't suggest again") :
                                  (chinese_ ? L"收起增强划词提示" : L"Collapse enhanced selection");
    describe(dismiss_, dismiss);
    tooltip(dismiss_, dismiss);
    banner_ = {embedded_ ? second : text.left, text.bottom - height, text.right, text.bottom};
    result.result_bottom = banner_.top - u(5);
    if (!embedded_) result.source_bottom = result.result_bottom = banner_.top - u(10);

    const auto center = banner_.top + top_pad + row_height / 2;
    if (icon_) icon_box_ = {banner_.left + u(10), center - icon_size / 2, banner_.left + u(10) + icon_size,
                            center - icon_size / 2 + icon_size};
    const auto title_left = banner_.left + inset;
    const auto close_x = banner_.right - u(8) - close_size;
    int button_left = close_x - u(6) - button_width;
    if (enabled_) button_left = std::min(button_left, title_left + text_width(dc, heading_, title) + u(8));
    SetWindowTextW(title_, title.c_str());
    SetWindowTextW(toggle_, button_text(action).c_str());
    describe(title_, enabled_ ? enabled_text : title + L" · " + app_.name);
    describe(toggle_, enabled_ ? off + L" · " + app_.name : enable_text);
    tooltip(toggle_, enabled_ ? enabled_text : enable_text);
    tooltip(title_, app_.name);
    place_control(title_, {title_left, center - title_height / 2, button_left - u(6), center - title_height / 2 + title_height});
    place_control(toggle_, {button_left, center - action_height / 2, button_left + button_width,
                            center - action_height / 2 + action_height});
    place_control(dismiss_, {close_x, center - close_size / 2, close_x + close_size, center - close_size / 2 + close_size});
    if (enabled_) ShowWindow(detail_, SW_HIDE);
    else place_control(detail_, {banner_.left + u(12), banner_.bottom - u(8) - detail_height,
                                 banner_.right - u(12), banner_.bottom - u(8)});
    return result;
}

void SelectionPrompt::paint(HDC dc, const UiTheme& theme, UiControlPainter& painter) const {
    if (banner_.empty()) return;
    if (!embedded_ && !theme.contrast) {
        draw_themed_card(dc, native(banner_), 10, theme, dpi_, theme.canvas_bg, &painter, true);
    } else {
        const RECT line{banner_.left + dip(10, dpi_), banner_.top, banner_.right - dip(10, dpi_), banner_.top + 1};
        draw_theme_divider(dc, line, theme, theme.card_bg);
    }
    if (icon_ && !icon_box_.empty()) DrawIconEx(dc, icon_box_.left, icon_box_.top, icon_, icon_box_.width(),
                                               icon_box_.height(), 0, nullptr, DI_NORMAL);
}

bool SelectionPrompt::draw_button(const NMCUSTOMDRAW& draw, const UiTheme& theme, UiControlPainter& painter) const {
    const auto button = draw.hdr.hwndFrom;
    if (!parent_ || theme.contrast || (button != manage_ && button != toggle_ && button != dismiss_)) return false;
    if (button != toggle_ || enabled_) {
        const auto font = button == manage_ ? small_ : button == toggle_ ? action_font_ : heading_;
        return draw_themed_button_cd(draw, font, theme, dpi_,
            button == manage_ ? theme.canvas_bg : theme.card_bg, false, button != dismiss_ && enabled_,
            UiGlyph::None, &painter, true);
    }
    // Keep the opt-in pill monochrome, leaving the blue translation actions unambiguous.
    RECT bounds{};
    GetClientRect(button, &bounds);
    auto* target = painter.begin(draw.hdc, bounds);
    if (!target) return false;
    const bool hot = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
    const auto fill = theme.dark ? color(hot ? 0xffdde4ef : 0xfff7f9fc) : color(hot ? 0xff303744 : 0xff15181e);
    const float radius = bounds.bottom / 2.0f;
    target->Clear(theme.card_bg);
    target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, static_cast<float>(bounds.right),
        static_cast<float>(bounds.bottom)), radius, radius), painter.brush(fill));
    painter.end();
    const auto saved = SaveDC(draw.hdc);
    SelectObject(draw.hdc, action_font_);
    SetTextColor(draw.hdc, theme.dark ? RGB(17, 20, 26) : RGB(255, 255, 255));
    SetBkMode(draw.hdc, TRANSPARENT);
    wchar_t text[256]{};
    GetWindowTextW(button, text, static_cast<int>(std::size(text)));
    DrawTextW(draw.hdc, text, -1, &bounds, DT_VCENTER | DT_CENTER | DT_SINGLELINE | DT_HIDEPREFIX);
    if ((draw.uItemState & CDIS_FOCUS) || GetFocus() == button) {
        InflateRect(&bounds, -dip(7, dpi_), -dip(4, dpi_));
        DrawFocusRect(draw.hdc, &bounds);
    }
    RestoreDC(draw.hdc, saved);
    return true;
}

} // namespace wsnip::win
