#include "win/recording_session.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <imm.h>
#include <oleacc.h>

namespace wsnip::win {
namespace {
constexpr std::array widths{2.5f, 4.0f, 6.5f};
// These two MSAA GUIDs are declared by the SDK but have no symbol in its
// import libraries. Use the published values for dynamic property annotation.
constexpr GUID acc_prop_services{0xb5f8350b, 0x0548, 0x48b1, {0xa6, 0xee, 0x88, 0xbd, 0x00, 0xb4, 0xa5, 0xe7}};
constexpr GUID acc_name{0x608d3df8, 0x8128, 0x4aa7, {0xa4, 0x28, 0xf5, 0x5e, 0x49, 0x26, 0x72, 0x91}};
struct Words { const wchar_t* zh; const wchar_t* en; };
constexpr std::array<Words, recording_tools.size()> tool_labels{{
    {L"画笔", L"Pen"}, {L"荧光笔", L"Marker"}, {L"箭头", L"Arrow"}, {L"矩形", L"Box"},
    {L"椭圆", L"Ellipse"}, {L"序号", L"Step"}, {L"文字", L"Text"}, {L"聚光灯", L"Focus"},
}};
constexpr std::array<Words, annotation_colors.size()> color_labels{{
    {L"红色", L"Red"}, {L"橙色", L"Orange"}, {L"黄色", L"Yellow"}, {L"绿色", L"Green"},
    {L"蓝色", L"Blue"}, {L"白色", L"White"}, {L"墨色", L"Ink"},
}};

bool ime_composing(HWND editor) {
    const auto context = ImmGetContext(editor);
    if (!context) return false;
    const bool composing = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) > 0;
    ImmReleaseContext(editor, context);
    return composing;
}
} // namespace

bool RecordingSession::build_drawing_controls() {
    const auto scale = [this](int x) { return dip(x, dpi_); };
    const auto create = [&](const wchar_t* type, const wchar_t* label, DWORD style, Rect area, DrawingId id) {
        const auto control = CreateWindowExW(0, type, label, WS_CHILD | style, scale(area.left), scale(area.top),
            scale(area.right) - scale(area.left), scale(area.bottom) - scale(area.top), panel_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT)), FALSE);
        return control;
    };
    const auto button = [&](Words words, DWORD style, Rect area, DrawingId id) {
        return create(L"BUTTON", prefs_.label(words.zh, words.en), style, area, id);
    };
    constexpr DWORD toggle = WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE;
    hud_[0] = button({L"点击波纹", L"Click ripples"}, toggle | WS_GROUP, {198, 12, 304, 42}, ClickHud);
    hud_[1] = button({L"快捷键提示", L"Shortcut badges"}, toggle, {310, 12, 422, 42}, KeyHud);
    if (!hud_[0] || !hud_[1]) return false;
    SendMessageW(hud_[0], BM_SETCHECK, BST_CHECKED, 0);

    for (size_t i = 0; i < tools_.size(); ++i) {
        const int x = 10 + static_cast<int>(i) * 52;
        tools_[i] = button(tool_labels[i], BS_AUTORADIOBUTTON | BS_PUSHLIKE | (i == 0 ? WS_TABSTOP | WS_GROUP : 0),
                           {x, 5, x + 49, 31}, static_cast<DrawingId>(ToolFirst + i));
        if (!tools_[i]) return false;
    }
    constexpr DWORD list = WS_GROUP | WS_TABSTOP | CBS_DROPDOWNLIST;
    styles_[0] = create(L"COMBOBOX", L"", list, {10, 35, 96, 200}, StyleColor);
    styles_[1] = create(L"COMBOBOX", L"", list, {101, 35, 183, 179}, StyleWidth);
    styles_[2] = button({L"激光", L"Laser"}, toggle, {189, 35, 245, 60}, Laser);
    styles_[3] = button({L"撤销", L"Undo"}, BS_OWNERDRAW | WS_TABSTOP, {251, 35, 301, 60}, UndoInk);
    styles_[4] = button({L"重做", L"Redo"}, BS_OWNERDRAW | WS_TABSTOP, {307, 35, 357, 60}, RedoInk);
    styles_[5] = button({L"清空", L"Clear"}, BS_OWNERDRAW | WS_TABSTOP, {363, 35, 422, 60}, ClearInk);
    if (std::ranges::find(styles_, nullptr) != styles_.end()) return false;
    const auto add = [&](HWND combo, Words value) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(value.zh, value.en)));
    };
    for (auto label : color_labels) add(styles_[0], label);
    add(styles_[1], {L"细线", L"Thin"});
    add(styles_[1], {L"标准线宽", L"Medium"});
    add(styles_[1], {L"粗线", L"Thick"});
    SendMessageW(styles_[0], CB_SETCURSEL, 0, 0);
    SendMessageW(styles_[1], CB_SETCURSEL, 1, 0);

    text_controls_[0] = create(L"EDIT", L"", WS_GROUP | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, {10, 35, 263, 61}, InkText);
    text_controls_[1] = button({L"添加", L"Apply"}, BS_OWNERDRAW | WS_TABSTOP, {269, 35, 339, 61}, ApplyText);
    text_controls_[2] = button({L"取消输入", L"Discard"}, BS_OWNERDRAW | WS_TABSTOP, {345, 35, 422, 61}, DiscardText);
    if (std::ranges::find(text_controls_, nullptr) != text_controls_.end()) return false;
    SendMessageW(text_controls_[0], EM_SETLIMITTEXT, 192, 0);
    SendMessageW(text_controls_[0], EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(prefs_.label(L"输入文字标签", L"Type an annotation")));
    set_drawing_accessibility(true);
    return true;
}

void RecordingSession::set_drawing_accessibility(bool enabled) {
    if (!styles_[0] || !styles_[1] || !text_controls_[0]) return;
    ComPtr<IAccPropServices> properties;
    if (FAILED(CoCreateInstance(acc_prop_services, nullptr, CLSCTX_INPROC_SERVER, IID_IAccPropServices,
                                reinterpret_cast<void**>(properties.GetAddressOf())))) return;
    const auto name = [&](HWND control, Words words) {
        if (enabled) properties->SetHwndPropStr(control, OBJID_CLIENT, CHILDID_SELF, acc_name, prefs_.label(words.zh, words.en));
        else properties->ClearHwndProps(control, OBJID_CLIENT, CHILDID_SELF, &acc_name, 1);
    };
    name(styles_[0], {L"标注颜色", L"Annotation color"});
    name(styles_[1], {L"标注线宽", L"Annotation width"});
    name(text_controls_[0], {L"文字标签", L"Annotation text"});
}

void RecordingSession::refresh_drawing_controls() {
    const bool recording = stage_ == Stage::Active || stage_ == Stage::Paused;
    const bool drawing = recording && ink_ && ink_->drawing();
    for (const auto control : hud_) ShowWindow(control, recording && !drawing ? SW_SHOWNA : SW_HIDE);
    for (const auto tool : tools_) ShowWindow(tool, drawing ? SW_SHOWNA : SW_HIDE);
    for (const auto style : styles_) ShowWindow(style, drawing && !editing_text_ ? SW_SHOWNA : SW_HIDE);
    for (const auto edit : text_controls_) ShowWindow(edit, drawing && editing_text_ ? SW_SHOWNA : SW_HIDE);
    if (drawing) {
        const auto it = std::ranges::find(recording_tools, ink_->tool());
        if (it != recording_tools.end())
            CheckRadioButton(panel_, ToolFirst, ToolFirst + static_cast<int>(tools_.size()) - 1,
                             ToolFirst + static_cast<int>(it - recording_tools.begin()));
    }
}

void RecordingSession::ink_changed() {
    if (!ink_) return;
    EnableWindow(styles_[3], ink_->can_undo());
    EnableWindow(styles_[4], ink_->can_redo());
    EnableWindow(styles_[5], ink_->has_ink());
    publish_overlay();
    arm_visual_timer();
}

void RecordingSession::toggle_drawing() {
    if (stage_ != Stage::Active) return;
    if (!ink_) {
        ink_.emplace(region_, dpi_, panel_);
        ink_->elapsed = [this] { return worker_.elapsed(); };
        ink_->on_change = [this] { ink_changed(); };
        ink_->on_drag = [this] { arm_visual_timer(); };
        ink_->on_text = [this] { begin_text(); };
    }
    if (editing_text_) end_text(false);
    const bool entering = !ink_->drawing();
    drawing_failed_ = !ink_->set_drawing(entering);
    refresh();
    if (entering && !drawing_failed_) {
        focus_controls();
        ink_changed();
    } else if (GetForegroundWindow() == panel_ && previous_focus_ && IsWindow(previous_focus_)) {
        SetForegroundWindow(previous_focus_);
    }
}

void RecordingSession::begin_text() {
    editing_text_ = true;
    SetWindowTextW(text_controls_[0], L"");
    refresh_drawing_controls();
    focus_controls();
}

void RecordingSession::end_text(bool commit) {
    if (!editing_text_ || !ink_) return;
    if (commit) {
        wchar_t text[193]{};
        GetWindowTextW(text_controls_[0], text, static_cast<int>(std::size(text)));
        ink_->set_text(text);
    }
    editing_text_ = false;
    ink_->finish_text(commit);
    SetWindowTextW(text_controls_[0], L"");
    refresh_drawing_controls();
    if (GetForegroundWindow() == panel_) SetFocus(tools_[6]);
}

bool RecordingSession::drawing_command(WPARAM wp) {
    const auto id = LOWORD(wp);
    const auto notification = HIWORD(wp);
    if (id == ClickHud || id == KeyHud) {
        if (notification != BN_CLICKED) return false;
        show_clicks_ = SendMessageW(hud_[0], BM_GETCHECK, 0, 0) == BST_CHECKED;
        show_keys_ = SendMessageW(hud_[1], BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (!show_clicks_) clicks_.clear();
        if (!show_keys_) badge_.reset();
        sync_input();
        publish_overlay();
        return true;
    }
    if (!ink_ || !ink_->drawing()) return false;
    if (notification == CBN_SELCHANGE && id == StyleColor) {
        const auto selection = SendMessageW(styles_[0], CB_GETCURSEL, 0, 0);
        if (selection >= 0 && static_cast<size_t>(selection) < annotation_colors.size()) ink_->color = annotation_colors[selection];
        return true;
    }
    if (notification == CBN_SELCHANGE && id == StyleWidth) {
        const auto selection = SendMessageW(styles_[1], CB_GETCURSEL, 0, 0);
        if (selection >= 0 && static_cast<size_t>(selection) < widths.size()) ink_->width = widths[selection];
        return true;
    }
    if (notification != BN_CLICKED) return false;
    if (id >= ToolFirst && id < ToolFirst + static_cast<int>(tools_.size())) {
        end_text(true);
        ink_->set_tool(recording_tools[id - ToolFirst]);
        refresh_drawing_controls();
        if (GetForegroundWindow() == panel_) SetFocus(tools_[id - ToolFirst]);
        return true;
    }
    switch (id) {
    case Laser: ink_->laser = SendMessageW(styles_[2], BM_GETCHECK, 0, 0) == BST_CHECKED; return true;
    case UndoInk: ink_->undo(); return true;
    case RedoInk: ink_->redo(); return true;
    case ClearInk: ink_->clear(); return true;
    case ApplyText: end_text(true); return true;
    case DiscardText: end_text(false); return true;
    default: return false;
    }
}

bool RecordingSession::route_drawing(MSG& msg) {
    if (msg.message != WM_KEYDOWN) return false;
    const auto key = msg.wParam;
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (editing_text_ && msg.hwnd == text_controls_[0]) {
        if (key != VK_RETURN && key != VK_ESCAPE) return false;
        if (ime_composing(text_controls_[0])) return false;
        end_text(key == VK_RETURN);
        return true;
    }
    if (!ink_ || !ink_->drawing() || editing_text_) return false;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (key == VK_ESCAPE) { toggle_drawing(); return true; }
    if (control && key == 'Z') { if (shift) ink_->redo(); else ink_->undo(); return true; }
    if (control && key == 'Y') { ink_->redo(); return true; }
    if (control || (GetKeyState(VK_MENU) & 0x8000)) return false;
    if (key >= '1' && key <= '8') { SendMessageW(tools_[key - '1'], BM_CLICK, 0, 0); return true; }
    if (key == 'F' && !(msg.lParam & (1L << 30))) { SendMessageW(styles_[2], BM_CLICK, 0, 0); return true; }
    if (key == 'C') { ink_->clear(); return true; }
    return false;
}

} // namespace wsnip::win
