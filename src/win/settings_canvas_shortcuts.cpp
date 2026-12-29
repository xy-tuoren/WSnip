#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"

#include <commctrl.h>
#include <imm.h>

namespace wsnip::win {
namespace {

struct Caption { const wchar_t* zh; const wchar_t* en; };

constexpr Caption names[]{
    {L"复制截图", L"Copy screenshot"}, {L"保存", L"Save"}, {L"桌面贴图", L"Pin to desktop"},
    {L"识字", L"OCR"}, {L"翻译", L"Translate"}, {L"滚动长截图", L"Scrolling capture"},
    {L"区域录屏", L"Region recording"}, {L"退出截图", L"Exit capture"},
    {L"矩形", L"Rectangle"}, {L"箭头", L"Arrow"}, {L"画笔", L"Pen"}, {L"文字", L"Text"},
    {L"步骤序号", L"Step number"}, {L"马赛克", L"Mosaic"}, {L"模糊", L"Blur"},
    {L"橡皮擦", L"Eraser"}, {L"文字胶囊", L"Text capsule"},
    {L"导出圆角", L"Rounded corners"}, {L"快捷水印", L"Watermark"}, {L"对齐窗口", L"Align window"},
    {L"复制色值", L"Copy color"}, {L"复制坐标", L"Copy coordinates"},
    {L"切换自动识别", L"Toggle automatic snap"}, {L"切换按键提示", L"Toggle shortcut hints"},
    {L"取色放大镜", L"Pixel magnifier"}, {L"像素卡尺", L"Pixel caliper"}, {L"相对坐标", L"Relative coordinates"},
};
static_assert(std::size(names) == default_canvas_keys.size());

const wchar_t* idle_hint(const Preferences& prefs) {
    return prefs.label(L"聚焦输入框后按字母或标点。退格键恢复该项默认值，重复按键会自动互换。",
        L"Focus a field and press a letter or punctuation key. Backspace resets it. Duplicate keys swap.");
}

} // namespace

void Settings::build_canvas_shortcuts() {
    button(ResetCanvasShortcuts, L"恢复默认", L"Reset", {-118, 26, -16, 54});
    child(WC_STATICW, idle_hint(prefs_), {18, 78, -16, 112}, SS_LEFT | SS_NOPREFIX, CanvasShortcutStatus);
    int y = 148;
    const auto group = [&](Caption heading, CanvasAction start, CanvasAction end) {
        shortcut_section(heading.zh, heading.en, y, static_cast<int>(canvas_index(end) - canvas_index(start)), 44);
        for (auto index = canvas_index(start); index < canvas_index(end); ++index) {
            child(WC_STATICW, prefs_.label(names[index].zh, names[index].en), {56, y + 8, -128, y + 36}, SS_CENTERIMAGE,
                  index == canvas_index(CanvasAction::Caliper) ? CaliperShortcutLabel : 0);
            const auto field = child(WC_EDITW, L"", {-108, y + 8, -16, y + 36},
                ES_READONLY | ES_CENTER | WS_TABSTOP, CanvasShortcutFirst + static_cast<int>(index), WS_EX_CLIENTEDGE);
            if (field) {
                ImmAssociateContextEx(field, nullptr, 0);
                SetWindowSubclass(field, canvas_shortcut_input, 1, reinterpret_cast<DWORD_PTR>(this));
            }
            y += 44;
        }
        y += 34;
    };
    group({L"输出与多模态动作", L"Output and actions"}, CanvasAction::Copy, CanvasAction::Rectangle);
    group({L"圈记标注工具", L"Annotation tools"}, CanvasAction::Rectangle, CanvasAction::Radius);
    group({L"画布选项", L"Canvas options"}, CanvasAction::Radius, CanvasAction::Count);
    refresh_canvas_shortcuts();
}

void Settings::refresh_canvas_shortcuts() {
    const auto ruler = canvas_index(CanvasAction::Caliper);
    const auto help = std::wstring(prefs_.label(L"像素卡尺  ·  十字线 Shift+", L"Caliper  ·  Crosshair Shift+")) +
                      canvas_key_name(prefs_.canvas_keys[ruler]);
    SetDlgItemTextW(hwnd_, CaliperShortcutLabel, help.c_str());
    for (size_t i = 0; i < prefs_.canvas_keys.size(); ++i) {
        const auto field = GetDlgItem(hwnd_, CanvasShortcutFirst + static_cast<int>(i));
        if (!field) continue;
        SetWindowTextW(field, canvas_key_name(prefs_.canvas_keys[i]).c_str());
        if (GetFocus() == field) SendMessageW(field, EM_SETSEL, 0, -1);
    }
}

void Settings::apply_canvas_shortcuts(const CanvasKeys& keys) {
    if (keys == prefs_.canvas_keys) return;
    auto draft = prefs_;
    draft.canvas_keys = keys;
    if (apply_settings_(std::move(draft)).outcome == ApplyPreferences::Saved) {
        refresh_canvas_shortcuts();
        SetDlgItemTextW(hwnd_, CanvasShortcutStatus, idle_hint(prefs_));
    } else SetDlgItemTextW(hwnd_, CanvasShortcutStatus,
        prefs_.label(L"无法保存截图内按键。请重试。", L"Couldn't save canvas keys. Try again."));
}

void Settings::record_canvas_shortcut(HWND field, UINT key) {
    const auto index = static_cast<size_t>(GetDlgCtrlID(field) - CanvasShortcutFirst);
    if (index >= prefs_.canvas_keys.size()) return;
    if (key == VK_BACK || key == VK_DELETE) key = default_canvas_keys[index];
    if (!accepts_canvas_key(key) || GetKeyState(VK_CONTROL) < 0 || GetKeyState(VK_MENU) < 0 ||
        GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) {
        SetDlgItemTextW(hwnd_, CanvasShortcutStatus, prefs_.label(L"请直接按 A–Z 或 ; ' , . \\ 。数字和方向键已保留。",
            L"Press A–Z or ; ' , . \\ by itself. Number and arrow keys are reserved."));
        return;
    }
    auto keys = prefs_.canvas_keys;
    const auto other = bind_canvas_key(keys, static_cast<CanvasAction>(index), key);
    apply_canvas_shortcuts(keys);
    if (prefs_.canvas_keys != keys) return;
    auto feedback = canvas_key_name(key) + L"  ·  " + prefs_.label(names[index].zh, names[index].en);
    if (other) {
        const auto i = canvas_index(*other);
        feedback += L"    ↔    " + canvas_key_name(keys[i]) + L"  ·  " + prefs_.label(names[i].zh, names[i].en);
    }
    SetDlgItemTextW(hwnd_, CanvasShortcutStatus, feedback.c_str());
}

LRESULT CALLBACK Settings::canvas_shortcut_input(HWND field, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    if (message == WM_SYSKEYDOWN && wp == VK_F4) return DefSubclassProc(field, message, wp, lp);
    if (message == WM_GETDLGCODE && lp) {
        const auto* event = reinterpret_cast<const MSG*>(lp);
        if (event->message == WM_KEYDOWN || event->message == WM_SYSKEYDOWN) {
            if (event->wParam == VK_TAB || (event->message == WM_SYSKEYDOWN && event->wParam == VK_F4)) return 0;
            return DLGC_WANTMESSAGE;
        }
    }
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
        auto* settings = reinterpret_cast<Settings*>(data);
        if (wp == VK_ESCAPE) {
            SetFocus(GetDlgItem(settings->hwnd_, SwitchShortcutPage));
            SetDlgItemTextW(settings->hwnd_, CanvasShortcutStatus, idle_hint(settings->prefs_));
            return 0;
        }
        if (wp != VK_TAB) {
            if (wp != VK_SHIFT && wp != VK_CONTROL && wp != VK_MENU && !(lp & (1LL << 30))) {
                try { settings->record_canvas_shortcut(field, static_cast<UINT>(wp)); }
                catch (...) { settings->close(); }
            }
            return 0;
        }
    }
    if (message == WM_CHAR || message == WM_SYSCHAR) return 0;
    if (message == WM_SETFOCUS) {
        const auto result = DefSubclassProc(field, message, wp, lp);
        SendMessageW(field, EM_SETSEL, 0, -1);
        return result;
    }
    return DefSubclassProc(field, message, wp, lp);
}

} // namespace wsnip::win
