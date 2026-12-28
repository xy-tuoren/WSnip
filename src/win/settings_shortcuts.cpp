#include "win/settings.hpp"

#include "win/settings_control_ids.hpp"

#include <commctrl.h>

namespace wsnip::win {
namespace {
constexpr std::array shortcut_zh{L"区域截图", L"桌面贴图", L"截取当前显示器", L"延时截图", L"重截上次选区", L"显示 / 隐藏贴图",
    L"区域录屏", L"顶部暂存架", L"划词与文本翻译", L"翻译并替换", L"快捷识字", L"截图翻译", L"滚动长截图", L"公式识别"};
constexpr std::array shortcut_en{L"Region capture", L"Pin to desktop", L"Capture current display", L"Delayed capture", L"Repeat last region",
    L"Show / hide pins", L"Region recording", L"Capture shelf", L"Text translation", L"Translate and replace", L"OCR capture",
    L"Screenshot translation", L"Scrolling capture", L"Formula recognition"};
static_assert(shortcut_en.size() == default_hotkeys.size() && shortcut_zh.size() == default_hotkeys.size());
static_assert(ShortcutFirst + default_hotkeys.size() <= ShortcutPresetChoice);

constexpr auto presets = std::array{ShortcutPreset::Default, ShortcutPreset::AltLetters, ShortcutPreset::CtrlDigits, ShortcutPreset::FunctionKeys};

const wchar_t* shortcut_name(const Preferences& prefs, size_t index) {
    return prefs.chinese() ? shortcut_zh[index] : shortcut_en[index];
}

WORD native_hotkey(Hotkey key) {
    if (key.is_modifier_only()) return 0;
    UINT flags = 0;
    if (key.modifiers & MOD_CONTROL) flags |= HOTKEYF_CONTROL;
    if (key.modifiers & MOD_ALT) flags |= HOTKEYF_ALT;
    if (key.modifiers & MOD_SHIFT) flags |= HOTKEYF_SHIFT;
    if (MapVirtualKeyW(key.key, MAPVK_VK_TO_VSC_EX) & 0xff00) flags |= HOTKEYF_EXT;
    return MAKEWORD(key.key, flags);
}

bool shortcut_field(HWND window, HWND control) {
    if (!control || GetParent(control) != window) return false;
    const int index = GetDlgCtrlID(control) - ShortcutFirst;
    return index >= 0 && static_cast<size_t>(index) < default_hotkeys.size();
}

const wchar_t* shortcut_instructions(const Preferences& prefs) {
    return prefs.label(L"选中输入框后按下快捷键，或连按两次修饰键 / 组合键设为双击热键。按退格键清除。",
                       L"Focus a field and press a shortcut, or double-tap a modifier/chord. Press Backspace to clear.");
}

struct ShortcutCaption {
    std::wstring text;
    bool conflict{};
};

ShortcutCaption shortcut_caption(const Preferences& prefs, const HotkeyRegistrations& bindings, size_t index,
                                 const std::optional<Hotkey>& pending) {
    if (pending) {
        auto value = shortcut_text(*pending);
        if (pending->is_modifier_only() && value.ends_with(L"×2")) value.resize(value.size() - 2);
        return {value + L" …"};
    }
    const auto key = prefs.hotkeys[index];
    if (!key.key) return {prefs.label(L"未设置", L"None")};
    const auto state = prefs.hotkeys_enabled ? shortcut_status(prefs.hotkeys, bindings, index) : ShortcutStatus::Unassigned;
    return {shortcut_text(key), state == ShortcutStatus::Duplicate || state == ShortcutStatus::Unavailable};
}
} // namespace

void Settings::build_shortcuts() {
    if (canvas_shortcuts_page_) {
        build_canvas_shortcuts();
        return;
    }
    label(L"快捷键预设", L"Shortcut preset", {36, 112, 144, 138});
    choice(ShortcutPresetChoice, {148, 113, 358, 265}, {
        prefs_.label(L"自定义", L"Custom"), prefs_.label(L"Ctrl+Alt（默认）", L"Ctrl+Alt (default)"),
        prefs_.label(L"Alt + 字母", L"Alt + letters"), prefs_.label(L"Ctrl + 数字", L"Ctrl + digits"), L"F1–F10"}, 0);
    button(ApplyShortcutPreset, L"应用预设", L"Apply preset", {368, 112, 476, 138});
    button(ResetId, L"恢复默认", L"Reset defaults", {486, 112, 600, 138});
    button(ShortcutAudit, L"冲突体检…", L"Check conflicts…", {610, 112, 744, 138});

    const auto row = [&](Shortcut action, int left, int top) {
        const auto index = static_cast<size_t>(action);
        child(L"STATIC", shortcut_name(prefs_, index), {left, top, left + 174, top + 26}, SS_CENTERIMAGE);
        const auto control = child(HOTKEY_CLASSW, L"", {left + 178, top, left + 338, top + 26}, WS_TABSTOP,
            ShortcutFirst + static_cast<int>(index));
        if (control) SetWindowSubclass(control, shortcut_input, 1, reinterpret_cast<DWORD_PTR>(this));
    };
    constexpr int left = 36, right = 406;
    label(L"截图与录屏", L"Capture and recording", {left, 172, left + 338, 196});
    label(L"识别与翻译", L"Recognition and translation", {right, 172, right + 338, 196});
    constexpr std::array capture{Shortcut::Region, Shortcut::Fullscreen, Shortcut::Scroll, Shortcut::Delay,
        Shortcut::LastRegion, Shortcut::Recording};
    constexpr std::array recognize{Shortcut::Ocr, Shortcut::ScreenshotTranslation, Shortcut::Translation,
        Shortcut::TranslateReplace, Shortcut::Formula};
    for (int i = 0; i < static_cast<int>(capture.size()); ++i) row(capture[i], left, 202 + 32 * i);
    check(GlobalShortcutsEnabled, L"启用全局快捷键", L"Enable global shortcuts", {left, 412, left + 338, 438}, prefs_.hotkeys_enabled);
    for (int i = 0; i < static_cast<int>(recognize.size()); ++i) row(recognize[i], right, 202 + 32 * i);
    label(L"贴图与整理", L"Pins and organization", {right, 376, right + 338, 400});
    row(Shortcut::Pin, right, 406);
    row(Shortcut::TogglePins, right, 438);
    row(Shortcut::Shelf, right, 470);
    button(SwitchShortcutPage, L"截图内按键…", L"Screenshot canvas keys…", {left, 448, left + 250, 476});
    child(L"STATIC", shortcut_instructions(prefs_), {36, 512, 744, 538}, SS_CENTERIMAGE | SS_NOPREFIX, ShortcutHelpId);
    refresh_shortcuts();
}

void Settings::draw_shortcut(HWND control, HDC dc) const {
    if (!shortcut_field(hwnd_, control)) return;
    const auto index = static_cast<size_t>(GetDlgCtrlID(control) - ShortcutFirst);
    const auto pending = control == pending_shortcut_field_ ? pending_shortcut_ : std::nullopt;
    auto [text, conflict] = shortcut_caption(prefs_, shortcut_registrations_, index, pending);
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    RECT r{};
    GetClientRect(control, &r);
    const bool focused = GetFocus() == control;
    const bool unset = !pending && !prefs_.hotkeys[index].key;
    if (theme.contrast) {
        FillRect(dc, &r, GetSysColorBrush(focused ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        FrameRect(dc, &r, GetSysColorBrush(COLOR_WINDOWTEXT));
        if (focused) {
            RECT focus = r;
            InflateRect(&focus, -units(2), -units(2));
            DrawFocusRect(dc, &focus);
        }
    } else if (auto* target = ui_painter_.begin(dc, r)) {
        target->Clear(theme.card_bg);
        const float scale = dpi_ / 96.0f;
        const auto pill = D2D1::RoundedRect(D2D1::RectF(scale, scale, r.right - scale, r.bottom - scale),
                                             6 * scale, 6 * scale);
        const auto alert = theme.dark ? color(0xff472426) : color(0xfffceaea);
        const auto fill = conflict ? alert : focused ? theme.active_soft_fill : theme.seg_track_bg;
        target->FillRoundedRectangle(pill, ui_painter_.brush(fill));
        if (focused || conflict)
            target->DrawRoundedRectangle(pill, ui_painter_.brush(conflict ? theme.danger : theme.accent),
                                         std::max(1.0f, 1.25f * scale));
        ui_painter_.end();
    } else {
        FillRect(dc, &r, reinterpret_cast<HBRUSH>(control_colors(control, dc, true)));
        if (focused) DrawFocusRect(dc, &r);
    }
    SelectObject(dc, font_);
    SetBkMode(dc, TRANSPARENT);
    const auto ink = conflict ? theme.danger : focused ? theme.accent : unset ? theme.ink_muted : theme.ink_primary;
    SetTextColor(dc, theme.contrast ? GetSysColor(focused ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT) : to_colorref(ink));
    if (conflict) {
        const auto full = text + prefs_.label(L" · 冲突", L" · Conflict");
        SIZE size{};
        GetTextExtentPoint32W(dc, full.data(), static_cast<int>(full.size()), &size);
        text = size.cx + units(8) <= r.right ? full : L"!  " + text;
    }
    InflateRect(&r, -units(4), 0);
    DrawTextW(dc, text.c_str(), -1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
}

void Settings::refresh_shortcut_field(HWND field) {
    if (!shortcut_field(hwnd_, field) || closing_) return;
    const auto index = static_cast<size_t>(GetDlgCtrlID(field) - ShortcutFirst);
    const auto pending = field == pending_shortcut_field_ ? pending_shortcut_ : std::nullopt;
    auto [value, conflict] = shortcut_caption(prefs_, shortcut_registrations_, index, pending);
    if (pending) value += prefs_.label(L" 再按一次设为双击", L" Tap again for a double-tap shortcut");
    if (conflict) value += prefs_.label(L" · 快捷键冲突", L" · Shortcut conflict");
    const auto name = shortcut_name(prefs_, index);
    if (header_.accessibility) {
        auto* acc = header_.accessibility.Get();
        acc->SetHwndPropStr(field, msaa::client_id, CHILDID_SELF, msaa::name, name);
        acc->SetHwndPropStr(field, msaa::client_id, CHILDID_SELF, msaa::value, value.c_str());
        NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, field, OBJID_CLIENT, CHILDID_SELF);
    }
    if (GetFocus() == field) {
        std::wstring hint = std::wstring(name) + L" · " + value;
        if (!pending && !conflict) hint += prefs_.label(L"　按组合键更改，按退格键清除。", L"   Press a shortcut to change it. Backspace clears it.");
        SetDlgItemTextW(hwnd_, ShortcutHelpId, hint.c_str());
    }
    InvalidateRect(field, nullptr, FALSE);
}

void Settings::refresh_shortcuts() {
    for (size_t i = 0; i < prefs_.hotkeys.size(); ++i) {
        if (const auto field = GetDlgItem(hwnd_, ShortcutFirst + static_cast<int>(i))) {
            SendMessageW(field, HKM_SETHOTKEY, native_hotkey(prefs_.hotkeys[i]), 0);
            refresh_shortcut_field(field);
        }
    }
    size_t selected = 0;
    for (size_t i = 0; i < presets.size(); ++i) {
        if (prefs_.hotkeys == preset_hotkeys(presets[i])) { selected = i + 1; break; }
    }
    SendDlgItemMessageW(hwnd_, ShortcutPresetChoice, CB_SETCURSEL, selected, 0);
    SendDlgItemMessageW(hwnd_, GlobalShortcutsEnabled, BM_SETCHECK, prefs_.hotkeys_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
}

bool Settings::shortcut_command(int id, int notice) {
    if (notice != BN_CLICKED) return false;
    switch (id) {
    case SwitchShortcutPage:
        canvas_shortcuts_page_ = !canvas_shortcuts_page_;
        build();
        SetFocus(GetDlgItem(hwnd_, SwitchShortcutPage));
        return true;
    case ResetCanvasShortcuts: apply_canvas_shortcuts(default_canvas_keys); return true;
    case ResetId: apply_shortcuts(default_hotkeys, prefs_.hotkeys_enabled); return true;
    case GlobalShortcutsEnabled:
        apply_shortcuts(prefs_.hotkeys, IsDlgButtonChecked(hwnd_, GlobalShortcutsEnabled) == BST_CHECKED);
        return true;
    case ShortcutAudit: audit_shortcuts(); return true;
    case ApplyShortcutPreset: {
        const auto choice_index = SendDlgItemMessageW(hwnd_, ShortcutPresetChoice, CB_GETCURSEL, 0, 0);
        if (choice_index > 0 && static_cast<size_t>(choice_index) <= presets.size())
            apply_shortcuts(preset_hotkeys(presets[choice_index - 1]), prefs_.hotkeys_enabled);
        return true;
    }
    default: return false;
    }
}

void Settings::apply_shortcuts(const Hotkeys& shortcuts, bool enabled) {
    if (shortcuts == prefs_.hotkeys && enabled == prefs_.hotkeys_enabled) return;
    auto draft = prefs_;
    draft.hotkeys = shortcuts;
    draft.hotkeys_enabled = enabled;
    const auto change = apply_settings_(std::move(draft));
    refresh_shortcuts();
    if (change.outcome == ApplyPreferences::Saved) return;

    std::wstring message;
    if (change.outcome == ApplyPreferences::ShortcutRestoreFailed) {
        message = prefs_.label(L"部分原快捷键暂时无法注册。请运行冲突体检。",
            L"Some previous shortcuts could not be restored. Run the conflict check.");
    } else if (change.blocked_shortcut) {
        const auto index = *change.blocked_shortcut;
        message = shortcut_name(prefs_, index);
        message += L" (" + shortcut_text(shortcuts[index]) + L")\n\n";
        message += prefs_.label(L"此快捷键无法注册。请换一个组合键，再试一次。",
            L"This shortcut could not be registered. Choose a different key combination.");
    } else {
        message = prefs_.label(L"无法保存快捷键。", L"Couldn't save shortcuts.");
    }
    MessageBoxW(hwnd_, message.c_str(), prefs_.label(L"快捷键", L"Shortcuts"), MB_OK | MB_ICONWARNING);
}

void Settings::audit_shortcuts() {
    if (!prefs_.hotkeys_enabled) {
        MessageBoxW(hwnd_, prefs_.label(L"全局快捷键已关闭。重新启用后可检查注册状态。",
            L"Global shortcuts are off. Enable them to check registration."),
            prefs_.label(L"快捷键冲突体检", L"Shortcut conflict check"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    retry_shortcuts_();
    std::wstring problems;
    size_t active = 0;
    for (size_t i = 0; i < prefs_.hotkeys.size(); ++i) {
        const auto status = shortcut_status(prefs_.hotkeys, shortcut_registrations_, i);
        if (status == ShortcutStatus::Active) { ++active; continue; }
        if (status == ShortcutStatus::Unassigned) continue;
        problems += L"\n";
        problems += shortcut_name(prefs_, i);
        problems += L" (" + shortcut_text(prefs_.hotkeys[i]) + L")  ·  ";
        problems += status == ShortcutStatus::Duplicate ? prefs_.label(L"WSnip 内重复", L"Duplicate in WSnip")
                                                         : prefs_.label(L"系统未接受注册", L"Registration unavailable");
    }
    auto message = std::to_wstring(active) + prefs_.label(L" 个快捷键已生效。", active == 1 ? L" shortcut is active." : L" shortcuts are active.");
    if (!problems.empty()) {
        message += prefs_.label(L"\n\n更换无法注册的组合键，或释放占用后再试。", L"\n\nChange unavailable shortcuts or free them and try again.");
        message += L"\n" + problems;
    }
    MessageBoxW(hwnd_, message.c_str(), prefs_.label(L"快捷键冲突体检", L"Shortcut conflict check"),
        MB_OK | (problems.empty() ? MB_ICONINFORMATION : MB_ICONWARNING));
}

void Settings::record_shortcut(HWND field, Hotkey shortcut) {
    const auto index = static_cast<size_t>(GetDlgCtrlID(field) - ShortcutFirst);
    if (shortcut == prefs_.hotkeys[index]) return;
    if (!shortcut.is_modifier_only() &&
        (shortcut.key == VK_F12 || (shortcut.key && !shortcut.modifiers && (shortcut.key < VK_F1 || shortcut.key > VK_F24)))) {
        const auto message = shortcut.key == VK_F12
            ? prefs_.label(L"F12 由 Windows 保留。请换一个键。", L"Windows reserves F12. Choose another key.")
            : prefs_.label(L"请按带 Ctrl、Alt 或 Shift 的组合键，或使用功能键。", L"Press a key with Ctrl, Alt or Shift, or use a function key.");
        MessageBoxW(hwnd_, message, prefs_.label(L"快捷键", L"Shortcuts"), MB_OK | MB_ICONINFORMATION);
        return;
    }
    auto desired = prefs_.hotkeys;
    desired[index] = shortcut;
    apply_shortcuts(desired, prefs_.hotkeys_enabled);
}

void Settings::schedule_single_shortcut_commit(HWND field, Hotkey shortcut) {
    pending_shortcut_field_ = field;
    pending_shortcut_ = shortcut;
    refresh_shortcut_field(field);
    if (!SetTimer(hwnd_, shortcut_commit_timer, 450, nullptr)) flush_pending_shortcut_commit();
}

void Settings::cancel_pending_shortcut_commit() {
    if (hwnd_) KillTimer(hwnd_, shortcut_commit_timer);
    const auto field = std::exchange(pending_shortcut_field_, nullptr);
    pending_shortcut_.reset();
    if (field && IsWindow(field)) refresh_shortcut_field(field);
}

void Settings::flush_pending_shortcut_commit() {
    const auto field = pending_shortcut_field_;
    const auto shortcut = pending_shortcut_;
    cancel_pending_shortcut_commit();
    shortcut_recorder_.cancel_pending();
    // A single modifier is only a preview. It can be committed by a completed pair of taps.
    if (field && shortcut && !shortcut->is_modifier_only() && shortcut_field(hwnd_, field)) record_shortcut(field, *shortcut);
}

bool Settings::capture_registered_shortcut(Hotkey shortcut) {
    if (!hwnd_ || selected_tab_ != 1 || GetForegroundWindow() != hwnd_) return false;
    const auto focus = GetFocus();
    if (!shortcut_field(hwnd_, focus)) return false;
    if (shortcut_recorder_field_ != focus) {
        cancel_pending_shortcut_commit();
        shortcut_recorder_.cancel_pending();
        shortcut_recorder_field_ = focus;
    }
    const auto chord = shortcut_recorder_.feed_chord_key_down(shortcut.key, shortcut.modifiers, false, GetTickCount64());
    if (chord.combo) {
        cancel_pending_shortcut_commit();
        record_shortcut(focus, Hotkey{chord.combo->modifiers, chord.combo->vk, true});
        return true;
    }
    if (shortcut_recorder_.has_pending_chord()) {
        schedule_single_shortcut_commit(focus, shortcut);
    } else {
        cancel_pending_shortcut_commit();
        record_shortcut(focus, shortcut);
    }
    return true;
}

LRESULT CALLBACK Settings::shortcut_input(HWND control, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto* settings = reinterpret_cast<Settings*>(data);
    if (message == WM_GETDLGCODE && lp) {
        const auto* key = reinterpret_cast<const MSG*>(lp);
        if (key->message == WM_KEYDOWN || key->message == WM_SYSKEYDOWN ||
            key->message == WM_KEYUP || key->message == WM_SYSKEYUP)
            return key->wParam == VK_TAB || key->wParam == VK_ESCAPE ? 0 : DLGC_WANTMESSAGE;
    }
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        if (settings) {
            if (message == WM_KILLFOCUS && settings->pending_shortcut_field_ == control) {
                settings->flush_pending_shortcut_commit();
            } else {
                settings->cancel_pending_shortcut_commit();
            }
            settings->shortcut_recorder_.cancel_pending();
            settings->shortcut_recorder_field_ = message == WM_SETFOCUS ? control : nullptr;
            if (message == WM_KILLFOCUS) {
                settings->refresh_shortcuts();
                SetDlgItemTextW(settings->hwnd_, ShortcutHelpId, shortcut_instructions(settings->prefs_));
            } else settings->refresh_shortcut_field(control);
        }
        return DefSubclassProc(control, message, wp, lp);
    }
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_KEYUP || message == WM_SYSKEYUP) &&
        (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU)) {
        if (settings) {
            if (settings->shortcut_recorder_field_ != control) {
                settings->cancel_pending_shortcut_commit();
                settings->shortcut_recorder_.cancel_pending();
                settings->shortcut_recorder_field_ = control;
            }
            const bool is_down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            const bool extended = (lp & (1LL << 24)) != 0;
            uint32_t phys_vk = static_cast<uint32_t>(wp);
            if (wp == VK_CONTROL) phys_vk = extended ? VK_RCONTROL : VK_LCONTROL;
            else if (wp == VK_MENU) phys_vk = extended ? VK_RMENU : VK_LMENU;
            else if (wp == VK_SHIFT) phys_vk = MapVirtualKeyW((lp >> 16) & 0xff, MAPVK_VSC_TO_VK_EX);
            if (!phys_vk) phys_vk = static_cast<uint32_t>(wp);
            uint32_t active = 0;
            if (GetKeyState(VK_SHIFT) < 0) active |= MOD_SHIFT;
            if (GetKeyState(VK_CONTROL) < 0) active |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) < 0) active |= MOD_ALT;
            const auto step = settings->shortcut_recorder_.feed_modifier_event(phys_vk, is_down, active, GetTickCount64());
            if (step.kind == DoubleTapModifierResult::Kind::FirstTapCompleted) {
                settings->schedule_single_shortcut_commit(control, Hotkey{step.modifier, DoubleTapCombo::modifier_only_vk, true});
            } else if (step.kind == DoubleTapModifierResult::Kind::DoubleTapped) {
                settings->cancel_pending_shortcut_commit();
                try {
                    settings->record_shortcut(control, Hotkey{step.combo.modifiers, step.combo.vk, true});
                } catch (...) { settings->close(); }
            }
        }
        return 0;
    }
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && wp != VK_TAB && wp != VK_ESCAPE) {
        if (lp & (1LL << 30)) return 0;
        UINT modifiers = 0;
        if (GetKeyState(VK_SHIFT) < 0) modifiers |= MOD_SHIFT;
        if (GetKeyState(VK_CONTROL) < 0) modifiers |= MOD_CONTROL;
        if (GetKeyState(VK_MENU) < 0) modifiers |= MOD_ALT;
        const bool clear = !modifiers && (wp == VK_BACK || wp == VK_DELETE);
        if (settings && settings->shortcut_recorder_field_ != control) {
            settings->cancel_pending_shortcut_commit();
            settings->shortcut_recorder_.cancel_pending();
            settings->shortcut_recorder_field_ = control;
        }
        try {
            if (clear) {
                settings->cancel_pending_shortcut_commit();
                settings->shortcut_recorder_.cancel_pending();
                settings->record_shortcut(control, Hotkey{});
            } else {
                const auto chord = settings->shortcut_recorder_.feed_chord_key_down(
                    static_cast<uint32_t>(wp), modifiers, false, GetTickCount64());
                if (chord.combo) {
                    settings->cancel_pending_shortcut_commit();
                    settings->record_shortcut(control, Hotkey{chord.combo->modifiers, chord.combo->vk, true});
                } else if (settings->shortcut_recorder_.has_pending_chord()) {
                    settings->schedule_single_shortcut_commit(control, Hotkey{modifiers, static_cast<UINT>(wp), false});
                } else {
                    settings->cancel_pending_shortcut_commit();
                    settings->record_shortcut(control, Hotkey{modifiers, static_cast<UINT>(wp), false});
                }
            }
        } catch (...) { settings->close(); }
        return 0;
    }
    return DefSubclassProc(control, message, wp, lp);
}
} // namespace wsnip::win
