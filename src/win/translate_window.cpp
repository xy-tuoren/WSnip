#include "win/translate_window.hpp"
#include "win/clipboard_target.hpp"
#include "win/language_picker.hpp"

#include "win/messages.hpp"
#include "win/markdown_richedit.hpp"
#include "win/translation_direction.hpp"
#include "win/result_window_frame.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <algorithm>
#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <richedit.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Translate";
enum Control {
    Paste = 1, ClearSource, Service, Translate, Copy, Close, SourceLanguage, TargetLanguage, ReadSource, ReadResult, ServicePicker,
    ResultPicker, ComparisonPicker, History, Replace, FirstTask, Dictionary = FirstTask + 4, ReadWord, HideDefinition, PinWindow,
    MergeLines, SplitNames, SwapLanguages, DarkAppearance, ConfigureService, FirstTone
};
constexpr std::pair<const wchar_t*, const wchar_t*> task_labels[] = {
    {L"翻译", L"Translate"}, {L"润色", L"Polish"}, {L"纠错", L"Correct"}, {L"解释", L"Explain"}
};

void place(HWND window, int x, int y, int width, int height) {
    SetWindowPos(window, nullptr, x, y, std::max(1, width), std::max(1, height), SWP_NOACTIVATE | SWP_NOZORDER);
}
} // namespace

TranslateWindow::TranslateWindow(HWND host, Preferences& prefs, TranslationHistory* history, RecordSourceLanguage recorder)
    : host_(host), prefs_(prefs), history_(history), record_source_language_(std::move(recorder)),
      editor_font_(ResultWindowKind::TextTranslation) {}

TranslateWindow::~TranslateWindow() {
    if (pin_.control() && !closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    speech_.stop();
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    selection_prompt_.reset();
    if (accessibility_) {
        for (const auto control : {from_, to_, services_})
            if (control) accessibility_->ClearHwndProps(control, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
    }
    if (tips_ && IsWindow(tips_)) DestroyWindow(tips_);
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (heading_font_) DeleteObject(heading_font_);
    if (panel_) DeleteObject(panel_);
    if (card_) DeleteObject(card_);
    if (field_) DeleteObject(field_);
}

bool TranslateWindow::open(HWND foreground, Point anchor, std::wstring expected_selection, TextTask initial_task,
                           DWORD verified_clipboard_sequence, std::optional<ShortcutCopy> user_copy) {
    const auto original_focus = foreground_text_focus(foreground);
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW registration{};
    registration.hInstance = instance;
    registration.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    registration.lpszClassName = window_class;
    registration.lpfnWndProc = dispatch;
    registration.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&registration) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    source_app_key_ = app_memory_key(foreground);
    dpi_ = monitor_dpi(anchor);
    const auto kind = ResultWindowKind::TextTranslation;
    const bool follow_cursor = prefs_.translate_window_position == TranslateWindowPosition::FollowCursor && !result_window_pinned(kind);
    const auto invocation_point = follow_cursor ? std::optional{anchor} : std::nullopt;
    // The 450 DIP palette stacks the source above the result. An explicitly
    // resized window keeps its saved frame and can still open in two columns.
    const auto saved = load_result_window_frame(kind);
    automatic_height_ = !saved;
    const auto frame = resolve_result_window_frame(work_area(anchor), dpi_, {464, 278},
        {minimum_width, minimum_height}, saved, invocation_point);
    if (frame.empty()) return false;
    const auto title = prefs_.label(L"WSnip 划词与文本翻译", L"WSnip Text Translation");
    window_ = CreateWindowExW(0, window_class, title, integrated_frame,
        frame.left, frame.top, frame.width(), frame.height(), host_, nullptr, instance, this);
    if (!window_) return false;
    RECT initial{};
    placement_frame_ = GetWindowRect(window_, &initial) ? rect(initial) : frame;
    const auto child = [&](const wchar_t* type, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0) {
        return CreateWindowExW(extended, type, label, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    constexpr auto edit = WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN;
    constexpr auto combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS;
    for (size_t i = 0; i < task_buttons_.size(); ++i) {
        const auto [zh, en] = task_labels[i];
        const DWORD style = BS_AUTORADIOBUTTON | BS_PUSHLIKE | (i == 0 ? WS_GROUP | WS_TABSTOP : 0);
        task_buttons_[i] = child(L"BUTTON", prefs_.label(zh, en), style, FirstTask + static_cast<int>(i));
        if (!task_buttons_[i]) return false;
    }
    SendMessageW(task_buttons_.front(), BM_SETCHECK, BST_CHECKED, 0);
    dictionary_menu_ = child(L"BUTTON", prefs_.label(L"离线词典", L"Dictionary"), WS_GROUP | WS_TABSTOP, Dictionary);
    if (!dictionary_menu_) return false;
    if (history_) {
        history_button_ = child(L"BUTTON", prefs_.label(L"翻译历史", L"Translation history"), WS_GROUP | WS_TABSTOP, History);
        if (!history_button_) return false;
    }
    source_label_ = child(L"STATIC", prefs_.label(L"源语言", L"Source language"), SS_CENTERIMAGE | SS_ENDELLIPSIS | WS_GROUP);
    from_ = child(L"COMBOBOX", L"", combo, SourceLanguage);
    swap_languages_ = child(L"BUTTON", prefs_.label(L"互换语种", L"Swap languages"), WS_TABSTOP, SwapLanguages);
    if (!swap_languages_) return false;
    for (size_t i = 0; i < tone_buttons_.size(); ++i) {
        const DWORD style = BS_AUTORADIOBUTTON | BS_PUSHLIKE | (i == 0 ? WS_GROUP | WS_TABSTOP : 0);
        const auto button = child(L"BUTTON", tone_caption(static_cast<PolishTone>(i)), style, FirstTone + static_cast<int>(i));
        if (!button) return false;
        tone_buttons_[i] = button;
        ShowWindow(button, SW_HIDE);
    }
    select_tone(PolishTone::Natural);
    target_label_ = child(L"STATIC", prefs_.label(L"译文语言", L"Target language"), WS_GROUP | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    to_ = child(L"COMBOBOX", L"", combo, TargetLanguage);
    service_label_ = child(L"STATIC", prefs_.label(L"翻译服务", L"Translation service"), SS_CENTERIMAGE);
    services_ = child(L"COMBOBOX", L"", combo, ServicePicker);
    configure_service_ = child(L"BUTTON", prefs_.label(L"配置翻译服务…", L"Set up service…"), WS_TABSTOP, ConfigureService);
    if (!configure_service_) return false;
    original_label_ = child(L"STATIC", prefs_.label(L"原文", L"Source text"), SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOTIFY);
    source_ = child(L"EDIT", L"", edit, 0);
    merge_lines_ = child(L"BUTTON", prefs_.label(L"合并断行", L"Merge lines"), WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, MergeLines);
    split_names_ = child(L"BUTTON", prefs_.label(L"拆分标识符", L"Split identifiers"), WS_TABSTOP, SplitNames);
    if (!merge_lines_ || !split_names_) return false;
    SendMessageW(merge_lines_, BM_SETCHECK, prefs_.merge_translation_line_breaks ? BST_CHECKED : BST_UNCHECKED, 0);
    read_source_ = child(L"BUTTON", prefs_.label(L"朗读原文", L"Read source"), WS_TABSTOP | WS_DISABLED, ReadSource);
    constexpr DWORD term_style = SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX;
    definition_label_ = child(L"STATIC", L"", term_style);
    pronunciation_ = child(L"STATIC", L"", term_style);
    definition_ = child(L"EDIT", L"", edit | ES_READONLY, 0);
    read_word_ = child(L"BUTTON", prefs_.label(L"朗读词条", L"Read word"), WS_TABSTOP, ReadWord);
    hide_definition_ = child(L"BUTTON", prefs_.label(L"收起释义", L"Hide definition"), WS_TABSTOP, HideDefinition);
    if (!definition_label_ || !pronunciation_ || !definition_ || !read_word_ || !hide_definition_) return false;
    for (auto control : {definition_label_, pronunciation_, definition_, read_word_, hide_definition_}) ShowWindow(control, SW_HIDE);
    result_service_label_ = child(L"STATIC", prefs_.label(L"译文服务", L"Result service"), SS_CENTERIMAGE);
    result_services_ = child(L"COMBOBOX", L"", combo, ResultPicker);
    ShowWindow(result_service_label_, SW_HIDE);
    ShowWindow(result_services_, SW_HIDE);
    translated_label_ = child(L"STATIC", prefs_.label(L"译文", L"Translation"), SS_CENTERIMAGE);
    const auto* rich_class = result_richedit_class();
    translated_ = child(rich_class, L"", edit | ES_READONLY, 0);
    attach_result_richedit(translated_);
    read_result_ = child(L"BUTTON", prefs_.label(L"朗读译文", L"Read translation"), WS_TABSTOP | WS_DISABLED, ReadResult);
    comparison_service_label_ = child(L"STATIC", prefs_.label(L"对照服务", L"Comparison service"), SS_CENTERIMAGE);
    comparison_services_ = child(L"COMBOBOX", L"", combo, ComparisonPicker);
    comparison_label_ = child(L"STATIC", prefs_.label(L"对照译文", L"Comparison text"), SS_CENTERIMAGE);
    comparison_ = child(rich_class, L"", edit | ES_READONLY, 0);
    attach_result_richedit(comparison_);
    for (const auto comparison : {comparison_service_label_, comparison_services_, comparison_label_, comparison_}) ShowWindow(comparison, SW_HIDE);
    status_ = child(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOTIFY);
    replace_ = child(L"BUTTON", prefs_.label(L"回填选区", L"Replace selection"), WS_TABSTOP | WS_DISABLED, Replace);
    if (!replace_) return false;
    ShowWindow(replace_, SW_HIDE);
    dark_appearance_ = child(L"BUTTON", prefs_.label(L"深色外观", L"Dark mode"), WS_TABSTOP | BS_CHECKBOX | BS_PUSHLIKE, DarkAppearance);
    if (!dark_appearance_ || !pin_.create(window_, PinWindow, kind, prefs_)) return false;
    reload_pin();
    ShowWindow(pin_.control(), SW_SHOWNA);
    paste_ = child(L"BUTTON", prefs_.label(L"粘贴原文", L"Paste text"), WS_TABSTOP, Paste);
    clear_ = child(L"BUTTON", prefs_.label(L"清空", L"Clear"), WS_TABSTOP, ClearSource);
    settings_ = child(L"BUTTON", prefs_.label(L"服务设置", L"Service settings"), WS_TABSTOP, Service);
    translate_ = child(L"BUTTON", prefs_.label(L"翻译", L"Translate"), WS_TABSTOP, Translate);
    copy_ = child(L"BUTTON", prefs_.label(L"复制译文", L"Copy translation"), WS_TABSTOP, Copy);
    close_ = child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_TABSTOP, Close);
    if (!source_label_ || !from_ || !target_label_ || !to_ || !service_label_ || !services_ || !original_label_ || !source_ || !translated_label_ || !translated_ ||
        !read_source_ || !read_result_ || !result_services_ || !result_service_label_ || !status_ || !paste_ || !clear_ || !settings_ ||
        !comparison_service_label_ || !comparison_services_ || !comparison_label_ || !comparison_ || !translate_ || !copy_ || !close_) return false;
    SendMessageW(source_, EM_SETLIMITTEXT, translation_text_limit, 0);
    SendMessageW(translated_, is_result_richedit(translated_) ? EM_EXLIMITTEXT : EM_SETLIMITTEXT,
                 is_result_richedit(translated_) ? 0 : result_edit_limit,
                 is_result_richedit(translated_) ? result_edit_limit : 0);
    SendMessageW(comparison_, is_result_richedit(comparison_) ? EM_EXLIMITTEXT : EM_SETLIMITTEXT,
                 is_result_richedit(comparison_) ? 0 : result_edit_limit,
                 is_result_richedit(comparison_) ? result_edit_limit : 0);
    if (!initialize_language_combo(from_, prefs_.chinese(), LanguageMenu::Source, 0) ||
        !initialize_language_combo(to_, prefs_.chinese(), LanguageMenu::Target, prefs_.translation_target_choice(), prefs_.translation_style)) return false;
    msaa::create(accessibility_.GetAddressOf());
    name_selectors();
    for (HWND combo_ctrl : {from_, to_, services_, result_services_, comparison_services_})
        install_modern_combo_subclass(combo_ctrl, prefs_.appearance, prefs_.surface_style, false, ControlPalette::Result);
    for (HWND box : {source_, translated_, comparison_, definition_})
        install_modern_edit_subclass(box, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    if (!SetWindowSubclass(source_, source_input, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    install_tooltips();
    appearance();
    reload_services();
    if (initial_task != TextTask::Translate) select_task(initial_task);
    EnableWindow(copy_, FALSE);
    if (!foreground) {
        set_busy(false);
        task_hint();
        activate();
    } else {
        job_ = Job::Selection;
        translate_selection_on_open_ = !expected_selection.empty();
        selection_window_ = foreground;
        worker_ = std::jthread([this, foreground, original_focus, window = window_, expected = std::move(expected_selection),
                                bar_enabled = prefs_.selection_bubble, verified_clipboard_sequence, user_copy](std::stop_token stop) {
            try {
                DWORD process{};
                GetWindowThreadProcessId(foreground, &process);
                if (!stop.stop_requested() && original_focus && foreground_text_focus(foreground) == original_focus) {
                    if (expected.empty()) {
                        selection_ = explicit_selected_text(foreground, original_focus, stop, &restored_menu_text_, user_copy);
                    } else if (verified_clipboard_sequence) {
                        // The gesture already restored a menu copy or verified a terminal's own write.
                        // These custom controls need not support UIA selection or replacement.
                        if (allows_external_text(process) && verified_clipboard_sequence == GetClipboardSequenceNumber())
                            selection_ = expected;
                    } else selection_ = selected_text(foreground);
                    if (!expected.empty() && selection_ != expected) selection_.clear();
                    if (!stop.stop_requested() && !verified_clipboard_sequence && !restored_menu_text_ && !user_copy)
                        pending_edit_ = editable_selection(foreground, selection_);
                    if (bar_enabled && !stop.stop_requested() && !selection_.empty() &&
                        foreground_text_focus(foreground) == original_focus && clipboard_target(foreground, process) == ClipboardTarget::Image) {
                        auto app = selection_app(process);
                        if (app && (restored_menu_text_ || selection_rule(*app) == SelectionRule::Enabled))
                            pending_selection_app_ = std::move(app);
                    }
                }
            } catch (...) { selection_.clear(); pending_edit_.reset(); pending_selection_app_.reset(); }
            PostMessageW(window, worker_done, 0, 0);
        });
    }
    return true;
}

void TranslateWindow::activate(std::optional<Point> anchor) {
    if (closing_ || !window_) return;
    const auto focus = GetFocus();
    if (job_ != Job::Selection && IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
    if (anchor) follow_result_window_screen(window_, *anchor, pin_.kind(), dpi_, placement_frame_, moving_to_anchor_);
    // Keep the source application focused while reading its selection.
    if (job_ == Job::Selection) return;
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(IsChild(window_, focus) ? focus : source_);
    pin_.watch_foreground();
}

void TranslateWindow::reload_services() {
    if (closing_ || !services_) return;
    const auto& profiles = prefs_.translation_profiles;
    auto selected = profiles.primary;
    bool found = false;
    size_t enabled = 0;
    SendMessageW(services_, CB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < profiles.entries.size(); ++i) {
        const auto& entry = profiles.entries[i];
        const bool supports = supports_text_task(entry.connection.protocol, task_);
        const bool ready = translation_profile_ready(entry.connection);
        if (supports && ready) ++enabled;
        if (chosen_service_ && IsEqualGUID(entry.connection.credential_scope, *chosen_service_)) {
            selected = i;
            found = true;
        }
        std::wstring title = entry.display_name(prefs_.chinese());
        if (i == profiles.primary) title += prefs_.label(L"（默认）", L" (default)");
        if (!entry.connection.enabled) title += prefs_.label(L"（已停用）", L" (disabled)");
        else if (!ready) title += prefs_.label(L"（未就绪）", L" (not ready)");
        else if (!supports) title += prefs_.label(L"（仅翻译）", L" (translation only)");
        SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title.c_str()));
    }
    if (enabled >= 2) {
        const auto caption = task_ == TextTask::Translate
            ? prefs_.label(L"并行翻译（全部已启用服务）", L"Parallel translation (all enabled services)")
            : prefs_.label(L"并行处理（已启用的模型服务）", L"Parallel processing (enabled model services)");
        SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(caption));
        if (choose_all_services_) selected = profiles.entries.size();
    } else choose_all_services_ = false;
    if (!found) chosen_service_.reset();
    SendMessageW(services_, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
    service_row_ = profiles.entries.size() > 1 || enabled > 0;
    if (GetFocus() == (service_row_ ? configure_service_ : services_)) SetFocus(source_);
    ShowWindow(configure_service_, service_row_ ? SW_HIDE : SW_SHOWNA);
    ShowWindow(services_, service_row_ ? SW_SHOWNA : SW_HIDE);
    layout(true);
}

const wchar_t* TranslateWindow::task_caption() const {
    const auto [zh, en] = task_labels[static_cast<size_t>(task_)];
    return prefs_.label(zh, en);
}

const wchar_t* TranslateWindow::tone_caption(PolishTone tone) const {
    switch (tone) {
    case PolishTone::Concise: return prefs_.label(L"简洁", L"Concise");
    case PolishTone::Professional: return prefs_.label(L"专业", L"Professional");
    default: return prefs_.label(L"自然", L"Natural");
    }
}

void TranslateWindow::select_tone(PolishTone tone) {
    tone_ = tone;
    CheckRadioButton(window_, FirstTone, FirstTone + static_cast<int>(tone_buttons_.size()) - 1, FirstTone + static_cast<int>(tone));
}

void TranslateWindow::select_task(TextTask task) {
    if (job_ != Job::Idle || closing_ || task == task_) return;
    task_ = task;
    CheckRadioButton(window_, FirstTask, FirstTask + static_cast<int>(task_buttons_.size()) - 1, FirstTask + static_cast<int>(task_));
    invalidate_result();
    const bool translation = task == TextTask::Translate;
    const bool polish = task == TextTask::Polish;
    for (auto control : {source_label_, from_, swap_languages_}) {
        if (polish && GetFocus() == control) SetFocus(task_buttons_[static_cast<size_t>(task)]);
        ShowWindow(control, polish ? SW_HIDE : SW_SHOWNA);
    }
    for (auto button : tone_buttons_) {
        if (!polish && GetFocus() == button) SetFocus(task_buttons_[static_cast<size_t>(task)]);
        ShowWindow(button, polish ? SW_SHOWNA : SW_HIDE);
    }
    set_automatic_target_label(to_, translation ? L"" : polish ? prefs_.label(L"原文语言", L"Same as source")
                                                               : prefs_.label(L"界面语言", L"App language"));
    SetWindowTextW(translate_, task_caption());
    SetWindowTextW(target_label_, translation ? prefs_.label(L"译文语言", L"Target language") : prefs_.label(L"输出语言", L"Output language"));
    name_selectors();
    SetWindowTextW(translated_label_, translation ? prefs_.label(L"译文", L"Translation") : prefs_.label(L"结果", L"Result"));
    SetWindowTextW(result_service_label_, translation ? prefs_.label(L"译文服务", L"Result service") : prefs_.label(L"结果服务", L"Result service"));
    SetWindowTextW(comparison_label_, translation ? prefs_.label(L"对照译文", L"Comparison text") : prefs_.label(L"对照结果", L"Comparison result"));
    SetWindowTextW(copy_, translation ? prefs_.label(L"复制译文", L"Copy translation") : prefs_.label(L"复制结果", L"Copy result"));
    SetWindowTextW(read_result_, translation ? prefs_.label(L"朗读译文", L"Read translation") : prefs_.label(L"朗读结果", L"Read result"));
    reload_services();
    const auto active_profile = chosen_service_.value_or(prefs_.translation_profiles.default_service().connection.credential_scope);
    if (!choose_all_services_ && restore_cached_service(active_profile)) return;
    task_hint();
}

void TranslateWindow::task_hint() {
    if (composing_) return;
    if (choose_all_services_) {
        if (task_ == TextTask::Translate)
            status(L"执行时会将原文发送给所有已启用的服务。", L"All enabled services will receive the source text.");
        else status(L"执行时会将原文发送给已启用的模型服务。", L"All enabled model services will receive the source text.");
    } else if (task_ == TextTask::Polish)
        status(L"切换风格会重新润色。", L"A new tone reruns polishing.");
    else if (task_ == TextTask::Correct)
        status(L"所选语言仅用于说明改动。", L"Only notes use this language.");
    else if (!GetWindowTextLengthW(source_))
        status(L"输入或粘贴原文。", L"Enter or paste source text.");
    else if (task_ == TextTask::Translate)
        status(L"按 Ctrl+Enter 翻译。", L"Press Ctrl+Enter to translate.");
    else
        status(L"按 Ctrl+Enter 解释。", L"Press Ctrl+Enter to explain.");
}

void TranslateWindow::name_selectors() {
    if (!accessibility_) return;
    for (const auto& [control, label] : {std::pair{from_, source_label_}, std::pair{to_, target_label_},
                                        std::pair{services_, service_label_}}) {
        wchar_t name[64]{};
        GetWindowTextW(label, name, static_cast<int>(std::size(name)));
        accessibility_->SetHwndPropStr(control, msaa::client_id, CHILDID_SELF, msaa::name, name);
    }
}

UiTheme TranslateWindow::window_theme() const {
    return UiTheme::result(prefs_.appearance, prefs_.surface_style);
}

void TranslateWindow::appearance() {
    if (!close_) return;
    const auto theme = window_theme();
    const bool contrast = theme.contrast;
    const BOOL dark = theme.dark ? TRUE : FALSE;
    ink_ = contrast ? GetSysColor(COLOR_WINDOWTEXT) : to_colorref(theme.ink_primary);
    panel_color_ = contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.canvas_bg);
    card_color_ = contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg);
    field_color_ = contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg);
    if (panel_) DeleteObject(panel_);
    if (card_) DeleteObject(card_);
    if (field_) DeleteObject(field_);
    panel_ = CreateSolidBrush(panel_color_);
    card_ = CreateSolidBrush(card_color_);
    field_ = CreateSolidBrush(field_color_);
    apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    for (HWND combo : {from_, to_, services_, result_services_, comparison_services_})
        update_modern_control_theme(combo, prefs_.appearance, prefs_.surface_style, combo == result_services_ || combo == comparison_services_);
    for (HWND box : {source_, translated_, comparison_, definition_})
        update_modern_control_theme(box, prefs_.appearance, prefs_.surface_style, true);
    SendMessageW(dark_appearance_, BM_SETCHECK, dark ? BST_CHECKED : BST_UNCHECKED, 0);
    const bool losing_focus = contrast && GetFocus() == dark_appearance_;
    EnableWindow(dark_appearance_, !contrast);
    if (losing_focus) SetFocus(GetNextDlgTabItem(window_, dark_appearance_, FALSE));
    const auto label_font = [&](int weight) {
        return CreateFontW(-dip(12, dpi_), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, ui_font_family(prefs_.chinese()));
    };
    const auto font = label_font(FW_NORMAL);
    const auto heading = label_font(FW_SEMIBOLD);
    for (auto control : {original_label_, translated_label_, definition_label_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(heading ? heading : font), TRUE);
    for (auto control : {source_label_, target_label_, from_, swap_languages_, to_, service_label_, services_,
                         result_service_label_, result_services_, merge_lines_, split_names_, read_source_, read_result_, comparison_service_label_, comparison_services_,
                         comparison_label_, status_, paste_, clear_, settings_, translate_, copy_, close_, history_button_, configure_service_,
                         dictionary_menu_, pronunciation_, read_word_, hide_definition_, dark_appearance_, pin_.control()})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    for (const auto control : task_buttons_)
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    for (const auto control : tone_buttons_)
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    for (const auto combo : {from_, to_, services_}) {
        RECT bounds{};
        GetWindowRect(combo, &bounds);
        const int item = static_cast<int>(SendMessageW(combo, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
        const int chrome = static_cast<int>(bounds.bottom - bounds.top) - item;
        if (item > 0 && chrome >= 0 && chrome < dip(14, dpi_))
            SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), dip(25, dpi_) - chrome);
        SendMessageW(combo, CB_SETDROPPEDWIDTH, dip(combo == services_ ? 300 : 225, dpi_), 0);
    }
    editor_font_.apply(dpi_, {source_, translated_, comparison_, definition_});
    const int edit_margin = dip(4, dpi_);
    SendMessageW(source_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(edit_margin, edit_margin));
    SendMessageW(definition_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(edit_margin, edit_margin));
    style_result_richedit(translated_, theme, dpi_, true);
    style_result_richedit(comparison_, theme, dpi_, true);
    if (job_ != Job::Translation) render_visible_results();
    if (font_) DeleteObject(font_);
    font_ = font;
    if (heading_font_) DeleteObject(heading_font_);
    heading_font_ = heading;
    RedrawWindow(window_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

void TranslateWindow::status(const wchar_t* zh, const wchar_t* en) {
    const auto text = prefs_.label(zh, en);
    if (status_after_copy_) *status_after_copy_ = text;
    else show_status(text);
}

void TranslateWindow::show_status(const wchar_t* text) {
    // Editing the source can leave the same guidance in place for many keystrokes.
    if (read_edit(status_, 512) == text) return;
    SetWindowTextW(status_, text);
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
}

void TranslateWindow::end_copy_feedback() {
    KillTimer(window_, copy_feedback_timer);
    if (!status_after_copy_) return;
    auto text = std::move(*status_after_copy_);
    status_after_copy_.reset();
    show_status(text.c_str());
}

void TranslateWindow::reset_selection_prompt() {
    if (!selection_prompt_.active()) return;
    end_copy_feedback();
    const auto focused = GetFocus();
    if (focused && GetParent(focused) == window_ && GetDlgCtrlID(focused) >= SelectionPrompt::Manage &&
        GetDlgCtrlID(focused) <= SelectionPrompt::Dismiss) SetFocus(source_);
    selection_prompt_.reset();
    layout();
}

void TranslateWindow::refresh_selection_availability() {
    if (!prefs_.selection_bubble && !closing_) reset_selection_prompt();
}

void TranslateWindow::close() {
    if (closing_) return;
    remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    closing_ = true;
    ShowWindow(window_, SW_HIDE);
    session_cache_.clear();
    pin_.await_activation();
    selection_prompt_.reset();
    stop_speech();
    if (worker_.joinable()) worker_.request_stop();
    else if (!dictionary_dialog_open_) PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

void TranslateWindow::reload_pin() {
    if (pin_.control() && !closing_) pin_.reload();
}

LRESULT CALLBACK TranslateWindow::source_input(HWND edit, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& owner = *reinterpret_cast<TranslateWindow*>(data);
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(edit, source_input, id);
    if (!owner.closing_ && msg == WM_IME_STARTCOMPOSITION) {
        owner.composing_ = true;
        const auto empty = owner.prefs_.label(L"输入或粘贴原文。", L"Enter or paste source text.");
        wchar_t current[64]{};
        GetWindowTextW(owner.status_, current, static_cast<int>(std::size(current)));
        if (!GetWindowTextLengthW(edit) && std::wstring_view(current) == empty)
            SetWindowTextW(owner.status_, L"");
    } else if (!owner.closing_ && owner.composing_ && (msg == WM_IME_ENDCOMPOSITION || msg == WM_KILLFOCUS)) {
        owner.composing_ = false;
        owner.request_fit();
        if (owner.job_ == Job::Idle && !GetWindowTextLengthW(owner.status_)) owner.task_hint();
    }
    return DefSubclassProc(edit, msg, wp, lp);
}

bool TranslateWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    // An IME owns candidate navigation, cancellation and confirmation
    // until the edit control commits or abandons the composition.
    if (composing_ && message.hwnd == source_ && message.message >= WM_KEYFIRST && message.message <= WM_KEYLAST)
        return false;
    if (const auto zoom = result_font_zoom(message)) {
        if (!editor_font_.adjust(*zoom, dpi_, {source_, translated_, comparison_, definition_}))
            status(L"无法更改字号。", L"Couldn't change the text size.");
        else if (job_ != Job::Translation) {
            const auto theme = window_theme();
            style_result_richedit(translated_, theme, dpi_, true);
            style_result_richedit(comparison_, theme, dpi_, true);
            render_visible_results();
        }
        update_editor_scrollbar(source_);
        request_fit();
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_TAB && GetKeyState(VK_CONTROL) >= 0 &&
        (message.hwnd == source_ || message.hwnd == translated_ || message.hwnd == comparison_ || message.hwnd == definition_)) {
        // Multiline edits request Tab themselves. Keep plain Tab for dialog navigation.
        if (const auto next = GetNextDlgTabItem(window_, message.hwnd, GetKeyState(VK_SHIFT) < 0)) {
            SetFocus(next);
            reveal_focus();
            return true;
        }
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {from_, to_, services_, result_services_, comparison_services_}) if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
            SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
            return true;
        }
        if (selection_prompt_.expanded()) {
            selection_prompt_.collapse();
            layout();
            SetFocus(GetDlgItem(window_, SelectionPrompt::Manage));
            reveal_focus();
        } else close();
        return true;
    }
    if (message.message == WM_SYSKEYDOWN && message.wParam == VK_RETURN && GetKeyState(VK_MENU) < 0 && edit_target_) {
        start_replacement();
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && GetKeyState(VK_CONTROL) < 0) { start(); return true; }
    if (dictionary_menu_ && message.message == WM_KEYDOWN && message.wParam == 'D' && GetKeyState(VK_CONTROL) < 0) {
        start_dictionary_lookup();
        return true;
    }
    const auto prior = GetFocus();
    const bool handled = IsDialogMessageW(window_, &message) != FALSE;
    if (page_extent_ && prior != GetFocus()) reveal_focus();
    return handled;
}

LRESULT TranslateWindow::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_ACTIVATE:
        if (pin_.control() && !closing_) pin_.activation_changed(LOWORD(wp) != WA_INACTIVE && !HIWORD(wp));
        break;
    case WM_ACTIVATEAPP:
        if (!wp && pin_.control() && !closing_) pin_.activation_changed(false);
        break;
    case WM_TIMER:
        if (wp == copy_feedback_timer) {
            end_copy_feedback();
            layout();
            return 0;
        }
        if (wp == ResultWindowPin::dismiss_timer) {
            if (pin_.should_dismiss() && !dictionary_dialog_open_ && job_ != Job::Replacement) close();
            return 0;
        }
        break;
    case WM_NCCALCSIZE: return integrated_client(window_, wp, lp);
    case WM_NCHITTEST: return integrated_hit_test(window_, lp, dip(36, dpi_) - page_offset_, dpi_);
    case fit_content:
        fit_pending_ = false;
        if (automatic_height_ && !composing_ && !closing_) layout(true);
        return 0;
    case WM_SIZING:
        automatic_height_ = false;
        break;
    case WM_SIZE: layout(); return 0;
    case WM_VSCROLL: {
        if (lp || !page_extent_) break;
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_PAGE | SIF_TRACKPOS;
        if (!GetScrollInfo(window_, SB_VERT, &info)) break;
        const int line = dip(24, dpi_);
        const int page = std::max(line, static_cast<int>(info.nPage) - line);
        switch (LOWORD(wp)) {
        case SB_TOP: scroll_to(0); break;
        case SB_BOTTOM: scroll_to(page_extent_); break;
        case SB_LINEDOWN: scroll_to(page_offset_ + line); break;
        case SB_LINEUP: scroll_to(page_offset_ - line); break;
        case SB_PAGEDOWN: scroll_to(page_offset_ + page); break;
        case SB_PAGEUP: scroll_to(page_offset_ - page); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: scroll_to(info.nTrackPos); break;
        }
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (page_extent_ && !(LOWORD(wp) & MK_CONTROL)) {
            wheel_delta_ += GET_WHEEL_DELTA_WPARAM(wp);
            const int ticks = wheel_delta_ / WHEEL_DELTA;
            wheel_delta_ %= WHEEL_DELTA;
            if (ticks) {
                UINT lines = 3;
                SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
                const int jump = lines == WHEEL_PAGESCROLL ? page_extent_ :
                                 dip(18, dpi_) * static_cast<int>(std::min(lines, 100u));
                scroll_to(page_offset_ - ticks * jump);
            }
            return 0;
        }
        break;
    case WM_EXITSIZEMOVE:
        if (!closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
        return 0;
    case WM_GETMINMAXINFO: {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        const auto area = work_area(handle_point(rect(bounds), Handle::None));
        RECT client{};
        GetClientRect(window_, &client);
        const int frame = std::max(0, rect(bounds).height() - rect(client).height());
        const int height = std::max(dip(minimum_height, dpi_), minimum_client_height_ + frame);
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(area.width(), dip(minimum_width, dpi_)), std::min(area.height(), height)};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        RECT current{};
        // Carry a fresh palette over to the new display without turning the
        // system's DPI suggestion into a remembered user resize.
        const bool track = automatic_height_ && !moving_to_anchor_ && !IsZoomed(window_) &&
                           GetWindowRect(window_, &current) && rect(current) == placement_frame_;
        // A move to the invocation display already supplies a scaled work-area frame.
        if (!moving_to_anchor_) {
            const auto bounds = rect(*reinterpret_cast<const RECT*>(lp));
            // Skip the synchronous WM_SIZE pass with the old DPI's fonts.
            const bool previous = std::exchange(laying_out_, true);
            place(window_, bounds.left, bounds.top, bounds.width(), bounds.height());
            laying_out_ = previous;
        }
        appearance();
        layout(track);
        if (track && GetWindowRect(window_, &current)) placement_frame_ = rect(current);
        return 0;
    }
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_SETTINGCHANGE: case WM_THEMECHANGED:
        if (!closing_) { appearance(); layout(); }
        return 0;
    case WM_ERASEBKGND:
        // WM_PAINT redraws all cards after child positioning is complete.
        return 1;
    case WM_PRINTCLIENT:
        if (wp) paint_chrome(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        if (const auto dc = BeginPaint(window_, &ps)) {
            paint_chrome(dc);
            EndPaint(window_, &ps);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        if (!panel_ || !field_) break;
        const auto control = reinterpret_cast<HWND>(lp);
        const auto dc = reinterpret_cast<HDC>(wp);
        const bool result = control == source_ || control == translated_ || control == comparison_ || control == definition_;
        const bool on_card = selection_prompt_.on_card(control) || control == original_label_ || control == translated_label_ ||
            control == definition_label_ || control == pronunciation_ ||
            control == result_service_label_ || control == comparison_service_label_ || control == comparison_label_;
        const bool secondary = selection_prompt_.detail(control) || control == original_label_ || control == status_;
        auto color = secondary ? to_colorref(window_theme().ink_secondary) : ink_;
        if (control == pronunciation_ && !high_contrast()) color = to_colorref(window_theme().accent);
        SetTextColor(dc, color);
        SetBkColor(dc, result ? field_color_ : (on_card && card_ ? card_color_ : panel_color_));
        return reinterpret_cast<LRESULT>(result ? field_ : (on_card && card_ ? card_ : panel_));
    }
    case WM_NOTIFY:
        if (lp && tips_ && reinterpret_cast<const NMHDR*>(lp)->hwndFrom == tips_ &&
            reinterpret_cast<const NMHDR*>(lp)->code == TTN_GETDISPINFOW) {
            auto& tip = *reinterpret_cast<NMTTDISPINFOW*>(lp);
            const auto control = reinterpret_cast<HWND>(tip.hdr.idFrom);
            if (GetParent(control) == window_) {
                tip_text_ = read_edit(control, 512);
                tip.lpszText = tip_text_.data();
            }
            return 0;
        }
        if (lp && reinterpret_cast<const NMHDR*>(lp)->code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                const HWND ctrl = draw.hdr.hwndFrom;
                const auto theme = window_theme();
                if (selection_prompt_.draw_button(draw, theme, ui_painter_)) return CDRF_SKIPDEFAULT;
                const bool is_task = std::ranges::find(task_buttons_, ctrl) != task_buttons_.end();
                const bool is_tone = std::ranges::find(tone_buttons_, ctrl) != tone_buttons_.end();
                const bool segmented = is_task || is_tone;
                const bool on_card = ctrl == paste_ || ctrl == clear_ || ctrl == merge_lines_ || ctrl == split_names_ || ctrl == dictionary_menu_ || ctrl == read_source_ ||
                    ctrl == read_result_ || ctrl == read_word_ || ctrl == hide_definition_;
                const bool primary = translated_ready_ ? ctrl == copy_ : ctrl == translate_;
                const bool reading = (ctrl == read_source_ && speaking_ == SpeechPart::Source) ||
                    (ctrl == read_result_ && speaking_ == SpeechPart::Result) ||
                    (ctrl == read_word_ && speaking_ == SpeechPart::Headword);
                const bool active = (ctrl == pin_.control() && pin_.pinned()) ||
                    reading ||
                    (ctrl == task_buttons_[static_cast<size_t>(task_)]) ||
                    (task_ == TextTask::Polish && ctrl == tone_buttons_[static_cast<size_t>(tone_)]);
                UiGlyph glyph = UiGlyph::None;
                if (ctrl == swap_languages_) glyph = UiGlyph::Swap;
                else if (ctrl == split_names_ && draw.rc.right - draw.rc.left <= dip(31, dpi_)) glyph = UiGlyph::Braces;
                else if (ctrl == paste_) glyph = UiGlyph::Clipboard;
                else if (ctrl == dictionary_menu_) glyph = UiGlyph::Book;
                else if (ctrl == history_button_) glyph = UiGlyph::History;
                else if (ctrl == pin_.control()) glyph = pin_.pinned() ? UiGlyph::PinFilled : UiGlyph::Pin;
                else if (ctrl == dark_appearance_) glyph = theme.dark ? UiGlyph::Sun : UiGlyph::Moon;
                else if (ctrl == read_source_ || ctrl == read_result_ || ctrl == read_word_)
                    glyph = reading ? UiGlyph::VolumeOff : UiGlyph::VolumeOn;
                else if (ctrl == settings_) glyph = UiGlyph::Settings;
                else if (ctrl == copy_) glyph = UiGlyph::Copy;
                else if (ctrl == replace_) glyph = UiGlyph::Check;
                else if (ctrl == clear_) glyph = UiGlyph::Trash;
                else if (ctrl == close_ || (ctrl == hide_definition_ && !theme.contrast)) glyph = UiGlyph::Close;
                const D2D1_COLOR_F surface_bg = segmented ? theme.seg_track_bg : (on_card ? theme.card_bg : theme.canvas_bg);
                if (glyph != UiGlyph::None && ctrl != copy_ && ctrl != replace_ &&
                    (ctrl != swap_languages_ || draw.rc.right - draw.rc.left <= dip(32, dpi_)) &&
                    draw_tool_glyph_cd(draw, theme, dpi_, surface_bg, glyph, active, ui_painter_)) return CDRF_SKIPDEFAULT;
                if (draw_themed_button_cd(draw, font_, theme, dpi_, surface_bg, primary, active, glyph, &ui_painter_, segmented))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_COMMAND: {
        const auto id = LOWORD(wp), event = HIWORD(wp);
        if (page_extent_ && (event == EN_SETFOCUS || event == CBN_SETFOCUS || event == BN_SETFOCUS) &&
            reinterpret_cast<HWND>(lp) == GetFocus()) reveal_focus();
        if (id == SourceLanguage || id == TargetLanguage || id == ServicePicker) {
            const auto picker = id == SourceLanguage ? from_ : id == TargetLanguage ? to_ : services_;
            if (event == CBN_CLOSEUP || (event == CBN_SELCHANGE && !SendMessageW(picker, CB_GETDROPPEDSTATE, 0, 0)))
                layout(true);
        }
        if (event == EN_CHANGE && reinterpret_cast<HWND>(lp) == source_ && job_ == Job::Idle && !writing_source_) {
            reset_selection_prompt();
            source_before_merge_.reset();
            clear_edit_target();
            source_changed();
            task_hint();
        }
        if ((event == CBN_SELCHANGE || event == CBN_SELENDOK) && (id == SourceLanguage || id == TargetLanguage) &&
            (job_ == Job::Idle || job_ == Job::Translation)) {
            if (!accept_language_notification(reinterpret_cast<HWND>(lp), event)) return 0;
            const bool saved = id != TargetLanguage || prefs_.remember_translation_target(language_choice(to_), std::wstring(language_style(to_)));
            source_changed();
            layout();
            rerun_current_source();
            if (!saved) status(L"已在本窗切换语种，无法保存到设置。", L"Language changed for this window. Couldn't save the preference.");
            return 0;
        }
        if (event == CBN_SELCHANGE && id == ServicePicker && job_ == Job::Idle) {
            const auto chosen = SendMessageW(services_, CB_GETCURSEL, 0, 0);
            const auto& entries = prefs_.translation_profiles.entries;
            choose_all_services_ = chosen == static_cast<LRESULT>(entries.size());
            if (chosen >= 0 && static_cast<size_t>(chosen) < entries.size()) {
                chosen_service_ = entries[static_cast<size_t>(chosen)].connection.credential_scope;
            } else chosen_service_.reset();
            invalidate_result();
            layout();
            if (!choose_all_services_ && chosen_service_ && restore_cached_service(*chosen_service_)) return 0;
            task_hint();
            return 0;
        }
        if (event == CBN_SELCHANGE && id == ResultPicker) {
            const auto index = SendMessageW(result_services_, CB_GETCURSEL, 0, 0);
            if (index >= 0) show_result(static_cast<size_t>(index));
            return 0;
        }
        if (event == CBN_SELCHANGE && id == ComparisonPicker) {
            const auto index = SendMessageW(comparison_services_, CB_GETCURSEL, 0, 0);
            if (index < 0) return 0;
            const auto selected = static_cast<size_t>(index);
            if (selected == shown_response_) show_result(shown_comparison_);
            else show_comparison(selected);
            return 0;
        }
        if (event != BN_CLICKED || !lp) break;
        if (id >= SelectionPrompt::Manage && id <= SelectionPrompt::Dismiss) {
            if (!IsWindowVisible(window_)) return 0;
            const auto result = selection_prompt_.click(reinterpret_cast<HWND>(lp), prefs_.selection_bubble);
            if (result == SelectionPrompt::Action::SaveFailed) {
                status(L"未能保存增强划词设置。", L"Couldn't save the enhanced selection setting.");
            } else if (result == SelectionPrompt::Action::Changed) {
                layout();
                const auto next = selection_prompt_.expanded() ? SelectionPrompt::Toggle : SelectionPrompt::Manage;
                if (const auto focus = GetDlgItem(window_, next)) SetFocus(focus);
                else SetFocus(source_);
                reveal_focus();
            }
            return 0;
        }
        if (task_buttons_.front() && id >= FirstTask && id - FirstTask < static_cast<int>(task_buttons_.size())) {
            select_task(static_cast<TextTask>(id - FirstTask));
            return 0;
        }
        if (id >= FirstTone && id - FirstTone < static_cast<int>(tone_buttons_.size()) && task_ == TextTask::Polish) {
            const auto tone = static_cast<PolishTone>(id - FirstTone);
            if (tone != tone_ && (job_ == Job::Idle || job_ == Job::Translation)) {
                select_tone(tone);
                invalidate_result();
                rerun_current_source();
            }
            return 0;
        }
        switch (id) {
        case Paste: {
            auto text = clipboard_text(window_);
            if (text.size() > translation_text_limit) status(L"原文太长，请分段粘贴。", L"Source text is too long. Paste a shorter passage.");
            else if (text.empty()) status(L"剪贴板没有文本。", L"There is no text on the clipboard.");
            else if (load_source(std::move(text))) {
                reset_selection_prompt();
                clear_edit_target();
                task_hint();
                SetFocus(source_);
            }
            return 0;
        }
        case ClearSource: clear_source(); return 0;
        case ConfigureService: case Service: PostMessageW(host_, translation_settings, 0, 0); return 0;
        case DarkAppearance:
            if (!high_contrast()) {
                const auto next = dark_appearance(prefs_.appearance) ? Appearance::Light : Appearance::Dark;
                if (!apply_appearance(host_, prefs_, next)) status(L"无法保存外观。", L"Couldn't save the appearance.");
            }
            return 0;
        case Translate: start(); return 0;
        case MergeLines: toggle_merge_lines(); return 0;
        case SwapLanguages: swap_languages(); return 0;
        case SplitNames: split_identifiers(); return 0;
        case Copy: copy(); return 0;
        case ReadSource: read_aloud(SpeechPart::Source); return 0;
        case ReadResult: read_aloud(SpeechPart::Result); return 0;
        case Dictionary: show_dictionary_menu(); return 0;
        case ReadWord: read_aloud(SpeechPart::Headword); return 0;
        case HideDefinition: hide_definition(); return 0;
        case History: show_history(); return 0;
        case Replace: start_replacement(); return 0;
        case PinWindow:
            if (!pin_.toggle()) status(L"无法保存窗口置顶状态。", L"Couldn't save the window pin setting.");
            else if (pin_.pinned()) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_, true);
            return 0;
        case Close: close(); return 0;
        }
        break;
    }
    case new_text: drain(); return 0;
    case dictionary_ready: drain_dictionary(); return 0;
    case worker_done: finished(); return 0;
    case speech_event: {
        const auto result = speech_.receive_events();
        if (result != SpeechEnd::Pending) set_speaking(SpeechPart::None);
        if (result == SpeechEnd::Failed) status(L"朗读失败。", L"Couldn't read the text aloud.");
        return 0;
    }
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

LRESULT CALLBACK TranslateWindow::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<TranslateWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<TranslateWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_NCDESTROY) {
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) { self->close(); return 0; }
}

} // namespace wsnip::win
