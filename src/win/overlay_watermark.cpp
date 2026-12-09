#include "win/overlay.hpp"

#include "win/screen.hpp"
#include "wsnip_ids.h"

#include <commctrl.h>
#include <dwmapi.h>

namespace wsnip::win {
namespace {

struct WatermarkDialog {
    const Preferences& language;
    Point anchor;
    std::wstring text;
    WatermarkPreset preset;
    bool enabled;
    SYSTEMTIME date{};
    std::function<void(const WatermarkDialog&)> preview;

    void read(HWND dialog) {
        const auto chosen = SendDlgItemMessageW(dialog, IDC_WATERMARK_STYLE, CB_GETCURSEL, 0, 0);
        enabled = chosen > 0;
        if (enabled) preset.mode = chosen == 2 ? WatermarkMode::Tiled : WatermarkMode::Corner;
        preset.include_date = IsDlgButtonChecked(dialog, IDC_WATERMARK_DATE) == BST_CHECKED;
        preset.size_level = static_cast<int>(SendDlgItemMessageW(dialog, IDC_WATERMARK_SIZE, TBM_GETPOS, 0, 0));
        preset.opacity = static_cast<int>(SendDlgItemMessageW(dialog, IDC_WATERMARK_OPACITY, TBM_GETPOS, 0, 0));
        wchar_t value[watermark_text_limit + 1]{};
        GetDlgItemTextW(dialog, IDC_WATERMARK_TEXT, value, static_cast<int>(std::size(value)));
        text = value;
        SetDlgItemTextW(dialog, IDC_WATERMARK_SIZE_VALUE, std::to_wstring(preset.size_level).c_str());
        SetDlgItemTextW(dialog, IDC_WATERMARK_OPACITY_VALUE, (std::to_wstring(preset.opacity) + L"%").c_str());
        preview(*this);
    }

    void initialize(HWND dialog) {
        const auto label = [&](int id, const wchar_t* zh, const wchar_t* en) { SetDlgItemTextW(dialog, id, language.label(zh, en)); };
        SetWindowTextW(dialog, language.label(L"快捷水印", L"Capture watermark"));
        label(IDC_WATERMARK_STYLE_LABEL, L"样式", L"Style");
        label(IDC_WATERMARK_TEXT_LABEL, L"文字", L"Text");
        label(IDC_WATERMARK_SIZE_LABEL, L"大小", L"Size");
        label(IDC_WATERMARK_OPACITY_LABEL, L"不透明度", L"Opacity");
        label(IDC_WATERMARK_DATE, L"附加日期", L"Add date");
        label(IDOK, L"应用", L"Apply");
        label(IDCANCEL, L"取消", L"Cancel");
        CheckDlgButton(dialog, IDC_WATERMARK_DATE, preset.include_date ? BST_CHECKED : BST_UNCHECKED);
        const auto style = GetDlgItem(dialog, IDC_WATERMARK_STYLE);
        for (const auto* option : {language.label(L"关闭", L"Off"), language.label(L"角标", L"Corner"), language.label(L"平铺", L"Tiled")})
            SendMessageW(style, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
        SendMessageW(style, CB_SETCURSEL, enabled ? 1 + static_cast<WPARAM>(preset.mode) : 0, 0);
        SendDlgItemMessageW(dialog, IDC_WATERMARK_TEXT, EM_SETLIMITTEXT, watermark_text_limit, 0);
        SendDlgItemMessageW(dialog, IDC_WATERMARK_TEXT, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"WSnip"));
        SetDlgItemTextW(dialog, IDC_WATERMARK_TEXT, text.c_str());
        const auto setup_slider = [&](int id, int minimum, int position) {
            SendDlgItemMessageW(dialog, id, TBM_SETRANGE, TRUE, MAKELPARAM(minimum, 100));
            SendDlgItemMessageW(dialog, id, TBM_SETPAGESIZE, 0, 5);
            SendDlgItemMessageW(dialog, id, TBM_SETPOS, TRUE, position);
        };
        setup_slider(IDC_WATERMARK_SIZE, 1, preset.size_level);
        setup_slider(IDC_WATERMARK_OPACITY, 15, preset.opacity);
        if (const BOOL dark = language.appearance == Appearance::Dark || (language.appearance == Appearance::System && system_dark()))
            DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
        set_excluded_from_capture(dialog);
        const auto work = work_area(anchor);
        RECT frame{};
        GetWindowRect(dialog, &frame);
        const int width = frame.right - frame.left, height = frame.bottom - frame.top;
        const int gap = dip(10, monitor_dpi(anchor));
        const int left = anchor.x + gap + width <= work.right ? anchor.x + gap : anchor.x - width - gap;
        const int x = std::clamp(left, work.left, std::max(work.left, work.right - width));
        const int y = std::clamp(anchor.y - height / 2, work.top, std::max(work.top, work.bottom - height));
        SetWindowPos(dialog, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
};

INT_PTR CALLBACK dialog_message(HWND dialog, UINT message, WPARAM wp, LPARAM lp) try {
    if (message == WM_INITDIALOG) {
        auto& draft = *reinterpret_cast<WatermarkDialog*>(lp);
        draft.initialize(dialog);
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        draft.read(dialog);
        return TRUE;
    }
    auto* draft = reinterpret_cast<WatermarkDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    switch (message) {
    case WM_CLOSE: EndDialog(dialog, IDCANCEL); return TRUE;
    case WM_HSCROLL:
        if (const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp)); id == IDC_WATERMARK_SIZE || id == IDC_WATERMARK_OPACITY) {
            draft->read(dialog);
            return TRUE;
        }
        break;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDCANCEL || id == IDOK) {
            if (id == IDOK) draft->read(dialog);
            EndDialog(dialog, id);
            return TRUE;
        }
        if ((id == IDC_WATERMARK_STYLE && HIWORD(wp) == CBN_SELCHANGE) ||
            (id == IDC_WATERMARK_DATE && HIWORD(wp) == BN_CLICKED) ||
            (id == IDC_WATERMARK_TEXT && HIWORD(wp) == EN_CHANGE)) {
            draft->read(dialog);
            return TRUE;
        }
        break;
    }
    }
    return FALSE;
} catch (...) {
    EndDialog(dialog, IDCANCEL);
    return TRUE;
}
} // namespace

void Overlay::update_watermark(bool enabled, std::wstring_view text, WatermarkPreset preset, const SYSTEMTIME& date) {
    active_watermark_ = enabled ? resolve_watermark(text, preset, date) : CaptureWatermark{};
    tools_.watermark = enabled;
    watermark_layout_ = {};
    invalidate(unite(ui_bounds(), selection_));
}

void Overlay::edit_watermark() {
    if (ended_ || selection_.empty() || tools_.in_place || drag_ != Drag::None || viewport_worker_.joinable()) return;
    end_text(true);
    auto original = active_watermark_;
    const auto item = std::ranges::find(layout_.buttons, Item::Watermark, &ToolButton::item);
    auto anchor = screen_cursor();
    if (item != layout_.buttons.end()) {
        const auto center = handle_point(item->frame, Handle::None);
        POINT location{center.x, center.y};
        if (ClientToScreen(hwnd_, &location)) anchor = point(location);
    }
    WatermarkDialog draft{prefs_, anchor, prefs_.watermark, prefs_.watermark_preset, tools_.watermark, {},
        [this](const WatermarkDialog& value) { update_watermark(value.enabled, value.text, value.preset, value.date); }};
    GetLocalTime(&draft.date);
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_CAPTURE_WATERMARK),
                                        GetAncestor(hwnd_, GA_ROOT), dialog_message, reinterpret_cast<LPARAM>(&draft));
    if (result == IDOK) {
        auto previous = std::exchange(prefs_.watermark, draft.text.empty() ? std::wstring(L"WSnip") : std::move(draft.text));
        const auto preset = std::exchange(prefs_.watermark_preset, draft.preset);
        if ((prefs_.watermark != previous || prefs_.watermark_preset != preset) && !prefs_.save()) {
            prefs_.watermark = std::move(previous);
            prefs_.watermark_preset = preset;
            set_window_status(prefs_.label(L"水印预设未能保存。", L"Couldn't save the watermark preset."));
        }
    } else {
        active_watermark_ = std::move(original);
        tools_.watermark = !active_watermark_.empty();
        watermark_layout_ = {};
        invalidate(unite(ui_bounds(), selection_));
    }
    if (IsWindow(hwnd_)) SetFocus(hwnd_);
}

} // namespace wsnip::win
