#include "win/translate_window.hpp"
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

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Translate";
enum Control {
    Paste = 1, ClearSource, Service, Translate, Copy, Close, SourceLanguage, TargetLanguage, ReadSource, ReadResult, ServicePicker,
    ResultPicker, ComparisonPicker, History, Replace, FirstTask, Dictionary = FirstTask + 4, ReadWord, HideDefinition, PinWindow,
    MergeLines, SplitNames, SwapLanguages, DarkAppearance, FirstTone
};
constexpr int task_row_height = 34;
constexpr int stacked_language_title = 20;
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
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (panel_) DeleteObject(panel_);
    if (card_) DeleteObject(card_);
    if (field_) DeleteObject(field_);
}

bool TranslateWindow::open(HWND foreground, Point anchor, std::wstring expected_selection, TextTask initial_task) {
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
    const auto frame = resolve_result_window_frame(work_area(anchor), dpi_, {865, 480 + task_row_height},
        {645, 300 + task_row_height + stacked_language_title}, load_result_window_frame(kind), invocation_point);
    if (frame.empty()) return false;
    const auto title = prefs_.label(L"WSnip 划词与文本翻译", L"WSnip Text Translation");
    window_ = CreateWindowExW(0, window_class, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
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
    original_label_ = child(L"STATIC", prefs_.label(L"原文", L"Source text"), SS_CENTERIMAGE);
    source_ = child(L"EDIT", L"", edit, 0);
    merge_lines_ = child(L"BUTTON", prefs_.label(L"合并断行", L"Merge lines"), WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, MergeLines);
    split_names_ = child(L"BUTTON", prefs_.label(L"拆分标识符", L"Split identifiers"), WS_TABSTOP, SplitNames);
    if (!merge_lines_ || !split_names_) return false;
    SendMessageW(merge_lines_, BM_SETCHECK, prefs_.merge_translation_line_breaks ? BST_CHECKED : BST_UNCHECKED, 0);
    read_source_ = child(L"BUTTON", prefs_.label(L"朗读原文", L"Read source"), WS_TABSTOP | WS_DISABLED, ReadSource);
    definition_label_ = child(L"STATIC", prefs_.label(L"词典释义", L"Definition"), SS_CENTERIMAGE | SS_ENDELLIPSIS);
    definition_ = child(L"EDIT", L"", edit | ES_READONLY, 0);
    read_word_ = child(L"BUTTON", prefs_.label(L"朗读词条", L"Read word"), WS_TABSTOP, ReadWord);
    hide_definition_ = child(L"BUTTON", prefs_.label(L"收起释义", L"Hide definition"), WS_TABSTOP, HideDefinition);
    if (!definition_label_ || !definition_ || !read_word_ || !hide_definition_) return false;
    for (auto control : {definition_label_, definition_, read_word_, hide_definition_}) ShowWindow(control, SW_HIDE);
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
    status_ = child(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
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
    for (HWND combo_ctrl : {from_, to_, services_, result_services_, comparison_services_})
        install_modern_combo_subclass(combo_ctrl, prefs_.appearance, prefs_.surface_style, false);
    for (HWND box : {source_, translated_, comparison_, definition_})
        install_modern_edit_subclass(box, prefs_.appearance, prefs_.surface_style, true);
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
        worker_ = std::jthread([this, foreground, original_focus, window = window_, expected = std::move(expected_selection)](std::stop_token stop) {
            try {
                if (!stop.stop_requested() && (!original_focus || foreground_text_focus(foreground) == original_focus))
                    selection_ = expected.empty() ? explicit_selected_text(foreground, original_focus, stop) : selected_text(foreground);
                if (!expected.empty() && selection_ != expected) selection_.clear();
                if (!stop.stop_requested()) pending_edit_ = editable_selection(foreground, selection_);
            } catch (...) {}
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
        if (supports && entry.connection.enabled && valid_translation_profile(entry.connection)) ++enabled;
        if (chosen_service_ && IsEqualGUID(entry.connection.credential_scope, *chosen_service_)) {
            selected = i;
            found = true;
        }
        std::wstring title = entry.display_name(prefs_.chinese());
        if (i == profiles.primary) title += prefs_.label(L"（默认）", L" (default)");
        if (!entry.connection.enabled) title += prefs_.label(L"（已停用）", L" (disabled)");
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
    service_row_ = profiles.entries.size() > 1;
    if (!service_row_ && GetFocus() == services_) SetFocus(source_);
    ShowWindow(service_label_, service_row_ ? SW_SHOWNA : SW_HIDE);
    ShowWindow(services_, service_row_ ? SW_SHOWNA : SW_HIDE);
    layout();
}

void TranslateWindow::layout() {
    if (!close_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int w = area.right, h = area.bottom;
    const auto unit = [&](int n) { return dip(n, dpi_); };
    const int edge = unit(14), gap = unit(12), height = unit(29);
    const int column = std::max(1, (w - edge * 2 - gap) / 2);
    const int second = edge + column + gap;
    int language_row = edge;
    if (task_buttons_.front()) {
        const int count = static_cast<int>(task_buttons_.size());
        const int spacing = unit(4);
        const int history_width = history_button_ ? unit(138) : 0;
        const int dictionary_width = unit(104);
        const int dictionary_right = w - edge - history_width - (history_button_ ? gap : 0);
        const int room = dictionary_right - edge - dictionary_width - gap - (count - 1) * spacing;
        const int width = std::clamp(room / count, 1, unit(98));
        for (int i = 0; i < count; ++i)
            place(task_buttons_[i], edge + i * (width + spacing), edge, width, height);
        task_track_ = {edge - unit(3), edge - unit(2), edge + count * width + (count - 1) * spacing + unit(3), edge + height + unit(2)};
        place(dictionary_menu_, dictionary_right - dictionary_width, edge, dictionary_width, height);
        if (history_button_) place(history_button_, std::max(edge, w - edge - history_width), edge, history_width, height);
        language_row += unit(task_row_height);
    }
    const bool polish = task_ == TextTask::Polish;
    const bool stacked = !polish && w < unit(740);
    const int swap_width = unit(114);
    const int group_width = polish ? column : (w - 2 * edge - 2 * gap - swap_width) / 2;
    const int control_top = language_row + (stacked ? unit(stacked_language_title) : 0);
    const int label_width = stacked ? group_width : unit(116) - unit(4);
    const int indent = stacked ? 0 : unit(116);
    const auto language_group = [&](HWND label, HWND picker, int left) {
        place(label, left, language_row, label_width, stacked ? unit(stacked_language_title) : height);
        place(picker, left + indent, control_top, group_width - indent, unit(252));
    };
    if (polish) {
        const int spacing = unit(4);
        const int width = std::max(1, (column - 2 * spacing) / 3);
        for (int i = 0; i < static_cast<int>(tone_buttons_.size()); ++i)
            place(tone_buttons_[i], edge + i * (width + spacing), control_top, width, height);
        tone_track_ = {edge - unit(3), control_top - unit(2), edge + column + unit(3), control_top + height + unit(2)};
    } else {
        tone_track_ = {};
        language_group(source_label_, from_, edge);
        place(swap_languages_, edge + group_width + gap, control_top, swap_width, height);
    }
    language_group(target_label_, to_, w - edge - group_width);
    const int next_row = control_top + height + gap;
    if (service_row_) {
        const int service_label_width = unit(136);
        place(service_label_, edge, next_row, service_label_width - unit(4), height);
        place(services_, edge + service_label_width, next_row, w - edge * 2 - service_label_width, unit(238));
    }
    const int panel_top = next_row + (service_row_ ? height + unit(5) : 0), input_top = panel_top + unit(26);
    const int footer = h - edge - height, status_top = footer - height - unit(5);
    const int content_bottom = status_top - unit(4);
    const int speech_width = std::min(unit(178), column * 2 / 3);
    const auto text_header = [&](HWND label, HWND button, int x, int y) {
        place(label, x, y, column - speech_width - unit(6), unit(26));
        place(button, x + column - speech_width, y, speech_width, unit(24));
    };
    const auto result_edit = [&](int top) {
        if (result_service_row_) {
            const int label_width = unit(107);
            place(result_service_label_, second, top, label_width - unit(4), unit(28));
            place(result_services_, second + label_width, top, column - label_width, unit(188));
            top += unit(32);
        }
        const int available = content_bottom - top;
        const bool compare = result_service_row_ && available >= unit(122);
        if (compare != comparison_visible_) {
            comparison_visible_ = compare;
            if (!compare && (GetFocus() == comparison_ || GetFocus() == comparison_services_)) SetFocus(result_services_);
            for (const auto control : {comparison_service_label_, comparison_services_, comparison_label_, comparison_})
                ShowWindow(control, compare ? SW_SHOWNA : SW_HIDE);
            if (compare && shown_comparison_ < responses_.size()) {
                render_markdown_to_edit(comparison_, responses_[shown_comparison_].text,
                                        UiTheme::load(prefs_.appearance, prefs_.surface_style), dpi_);
            } else SetWindowTextW(comparison_, L"");
        }
        if (!compare) {
            place(translated_, second, top, column, available);
            return;
        }
        const int comparison_header = unit(54);
        const int first_height = (available - comparison_header) / 2;
        const int comparison_top = top + first_height + unit(5);
        const int comparison_label_width = unit(135);
        place(translated_, second, top, column, first_height);
        place(comparison_service_label_, second, comparison_top, comparison_label_width - unit(4), unit(28));
        place(comparison_services_, second + comparison_label_width, comparison_top, column - comparison_label_width, unit(188));
        place(comparison_label_, second, comparison_top + unit(28), column, unit(19));
        const int comparison_edit_top = top + first_height + comparison_header;
        place(comparison_, second, comparison_edit_top, column, content_bottom - comparison_edit_top);
    };
    const int spacing = unit(4), merge_width = unit(90), split_width = unit(108), read_width = unit(145);
    const bool wrap_tools = column < unit(76) + merge_width + split_width + read_width + 3 * spacing;
    const int source_top = input_top + (wrap_tools ? unit(28) : 0);
    if (wrap_tools) {
        text_header(original_label_, read_source_, edge, panel_top);
        place(merge_lines_, edge, input_top, merge_width, unit(24));
        place(split_names_, edge + merge_width + spacing, input_top, split_width, unit(24));
    } else {
        const int read_x = edge + column - read_width;
        const int split_x = read_x - spacing - split_width;
        const int merge_x = split_x - spacing - merge_width;
        place(original_label_, edge, panel_top, merge_x - spacing - edge, unit(26));
        place(merge_lines_, merge_x, panel_top, merge_width, unit(24));
        place(split_names_, split_x, panel_top, split_width, unit(24));
        place(read_source_, read_x, panel_top, read_width, unit(24));
    }
    text_header(translated_label_, read_result_, second, panel_top);
    const int content_height = content_bottom - source_top;
    const bool has_definition = !dictionary_word_.empty();
    const bool narrow = column < unit(276);
    const int definition_header = unit(6) + (narrow ? unit(24) : 0) + unit(26);
    const int source_height = has_definition ? std::clamp((content_height - definition_header) * 2 / 5, 1, unit(125)) : content_height;
    place(source_, edge, source_top, column, source_height);
    if (has_definition) {
        const int top = source_top + source_height + unit(6);
        const int word_button_width = narrow ? std::min(unit(98), (column - spacing) / 2) : unit(98);
        const int hide_width = narrow ? std::min(unit(104), column - spacing - word_button_width) : unit(104);
        place(definition_label_, edge, top, narrow ? column : column - word_button_width - hide_width - gap, unit(24));
        const int buttons_top = top + (narrow ? unit(24) : 0);
        place(read_word_, edge + column - word_button_width - hide_width - spacing, buttons_top, word_button_width, unit(24));
        place(hide_definition_, edge + column - hide_width, buttons_top, hide_width, unit(24));
        const int definition_top = buttons_top + unit(26);
        place(definition_, edge, definition_top, column, content_bottom - definition_top);
    }
    result_edit(input_top);
    const int card_pad = unit(6);
    left_card_ = {std::max(2, edge - card_pad), std::max(2, panel_top - unit(4)),
                  edge + column + card_pad, content_bottom + unit(4)};
    right_card_ = {second - card_pad, std::max(2, panel_top - unit(4)),
                   std::min(w - 2, second + column + card_pad), content_bottom + unit(4)};
    left_divider_y_ = source_top - unit(2);
    right_divider_y_ = input_top - unit(2);
    footer_divider_y_ = status_top - unit(4);
    const int pin_width = unit(112), dark_width = unit(96);
    const int dark_left = w - edge - pin_width - gap - dark_width;
    place(dark_appearance_, dark_left, status_top, dark_width, height);
    place(pin_.control(), w - edge - pin_width, status_top, pin_width, height);
    int status_right = dark_left - gap;
    if (edit_target_) {
        place(replace_, status_right - unit(145), status_top, unit(145), height);
        status_right -= unit(145) + gap;
    }
    place(status_, edge, status_top, status_right - edge, height);
    const int space = unit(6);
    const int clear_width = std::min(unit(66), std::max(unit(48), (w - 2 * edge) / 10));
    const int button = std::clamp((w - 2 * edge - clear_width - 5 * space) / 5, 1, unit(124));
    place(paste_, edge, footer, button, height);
    place(clear_, edge + button + space, footer, clear_width, height);
    place(settings_, edge + button + space + clear_width + space, footer, button, height);
    int right = w - edge;
    for (const auto control : {close_, copy_, translate_}) {
        place(control, right - button, footer, button, height);
        right -= button + space;
    }
    InvalidateRect(window_, nullptr, TRUE);
}

void TranslateWindow::paint_chrome(HDC dc) {
    RECT client{};
    GetClientRect(window_, &client);
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    FillRect(dc, &client, panel_ ? panel_ : GetSysColorBrush(COLOR_WINDOW));
    if (theme.contrast) return;
    if (!task_track_.empty())
        draw_themed_segmented_track(dc, native(task_track_), 8.5f, theme, dpi_, theme.canvas_bg, &ui_painter_);
    if (!tone_track_.empty())
        draw_themed_segmented_track(dc, native(tone_track_), 8.5f, theme, dpi_, theme.canvas_bg, &ui_painter_);
    if (!left_card_.empty()) {
        draw_themed_card(dc, native(left_card_), 10.0f, theme, dpi_, theme.canvas_bg, &ui_painter_, true);
        if (left_divider_y_ > left_card_.top + dip(4, dpi_) && left_divider_y_ < left_card_.bottom - dip(4, dpi_)) {
            const RECT line{left_card_.left + dip(8, dpi_), left_divider_y_, left_card_.right - dip(8, dpi_), left_divider_y_ + 1};
            if (auto* target = ui_painter_.begin(dc, line)) {
                target->Clear(theme.card_bg);
                auto* br = ui_painter_.brush(theme.divider);
                target->FillRectangle(D2D1::RectF(0.0f, 0.0f, static_cast<float>(line.right - line.left), 1.0f), br);
                ui_painter_.end();
            }
        }
    }
    if (!right_card_.empty()) {
        draw_themed_card(dc, native(right_card_), 10.0f, theme, dpi_, theme.canvas_bg, &ui_painter_, true);
        if (right_divider_y_ > right_card_.top + dip(4, dpi_) && right_divider_y_ < right_card_.bottom - dip(4, dpi_)) {
            const RECT line{right_card_.left + dip(8, dpi_), right_divider_y_, right_card_.right - dip(8, dpi_), right_divider_y_ + 1};
            if (auto* target = ui_painter_.begin(dc, line)) {
                target->Clear(theme.card_bg);
                auto* br = ui_painter_.brush(theme.divider);
                target->FillRectangle(D2D1::RectF(0.0f, 0.0f, static_cast<float>(line.right - line.left), 1.0f), br);
                ui_painter_.end();
            }
        }
    }
    if (footer_divider_y_ > 0 && footer_divider_y_ < client.bottom) {
        const RECT line{dip(14, dpi_), footer_divider_y_, client.right - dip(14, dpi_), footer_divider_y_ + 1};
        if (auto* target = ui_painter_.begin(dc, line)) {
            target->Clear(theme.canvas_bg);
            auto* br = ui_painter_.brush(theme.divider);
            target->FillRectangle(D2D1::RectF(0.0f, 0.0f, static_cast<float>(line.right - line.left), 1.0f), br);
            ui_painter_.end();
        }
    }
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
    if (choose_all_services_) {
        if (task_ == TextTask::Translate)
            status(L"执行时会将原文发送给所有已启用的服务。", L"Running this sends the source text to all enabled services.");
        else status(L"执行时会将原文发送给已启用的模型服务。", L"Running this sends the source text to the enabled model services.");
    } else if (task_ == TextTask::Polish)
        status(L"选择润色风格，有原文时切换风格会重新润色。", L"Changing the tone rewrites the current text.");
    else if (task_ == TextTask::Correct)
        status(L"纠错保留原文语言，输出语言用于说明改动。", L"Corrections keep the original language. The output language is used for the summary.");
    else if (task_ == TextTask::Translate)
        status(L"输入或粘贴原文，再点击翻译。", L"Enter or paste source text, then choose Translate.");
    else
        status(L"输入或粘贴原文，按 Ctrl+Enter 执行。", L"Enter or paste source text, then press Ctrl+Enter to run.");
}

void TranslateWindow::appearance() {
    if (!close_) return;
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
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
    const auto font = CreateFontW(-dip(14, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    for (auto control : {source_label_, target_label_, original_label_, translated_label_, from_, swap_languages_, to_, service_label_, services_,
                         result_service_label_, result_services_, merge_lines_, split_names_, read_source_, read_result_, comparison_service_label_, comparison_services_,
                         comparison_label_, status_, paste_, clear_, settings_, translate_, copy_, close_, history_button_,
                         dictionary_menu_, definition_label_, read_word_, hide_definition_, dark_appearance_, pin_.control()})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    for (const auto control : task_buttons_)
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    for (const auto control : tone_buttons_)
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    editor_font_.apply(dpi_, {source_, translated_, comparison_, definition_});
    const int edit_margin = dip(4, dpi_);
    SendMessageW(source_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(edit_margin, edit_margin));
    SendMessageW(definition_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(edit_margin, edit_margin));
    style_result_richedit(translated_, theme, dpi_, true);
    style_result_richedit(comparison_, theme, dpi_, true);
    if (job_ != Job::Translation) render_visible_results();
    if (font_) DeleteObject(font_);
    font_ = font;
    RedrawWindow(window_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

void TranslateWindow::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
}

void TranslateWindow::close() {
    if (closing_) return;
    remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    closing_ = true;
    session_cache_.clear();
    pin_.await_activation();
    stop_speech();
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else if (!dictionary_dialog_open_) PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

void TranslateWindow::reload_pin() {
    if (pin_.control() && !closing_) pin_.reload();
}

bool TranslateWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (const auto zoom = result_font_zoom(message)) {
        if (!editor_font_.adjust(*zoom, dpi_, {source_, translated_, comparison_, definition_}))
            status(L"无法更改字号。", L"Couldn't change the text size.");
        else if (job_ != Job::Translation) {
            const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
            style_result_richedit(translated_, theme, dpi_, true);
            style_result_richedit(comparison_, theme, dpi_, true);
            render_visible_results();
        }
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_TAB && GetKeyState(VK_CONTROL) >= 0 &&
        (message.hwnd == source_ || message.hwnd == translated_ || message.hwnd == comparison_ || message.hwnd == definition_)) {
        // Multiline edits request Tab themselves. Keep plain Tab for dialog navigation.
        if (const auto next = GetNextDlgTabItem(window_, message.hwnd, GetKeyState(VK_SHIFT) < 0)) {
            SetFocus(next);
            return true;
        }
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {from_, to_, services_, result_services_, comparison_services_}) if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
            SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
            return true;
        }
        close();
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
    return IsDialogMessageW(window_, &message) != FALSE;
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
        if (wp == ResultWindowPin::dismiss_timer) {
            if (pin_.should_dismiss() && !dictionary_dialog_open_ && job_ != Job::Replacement) close();
            return 0;
        }
        break;
    case WM_SIZE: layout(); return 0;
    case WM_EXITSIZEMOVE:
        if (!closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
        return 0;
    case WM_GETMINMAXINFO: {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        const auto area = work_area(handle_point(rect(bounds), Handle::None));
        const int minimum_height = 300 + task_row_height + stacked_language_title + (service_row_ ? 34 : 0) + (result_service_row_ ? 32 : 0);
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(area.width(), dip(645, dpi_)), std::min(area.height(), dip(minimum_height, dpi_))};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        // A move to the invocation display already supplies a scaled work-area frame.
        if (!moving_to_anchor_) {
            const auto bounds = rect(*reinterpret_cast<const RECT*>(lp));
            place(window_, bounds.left, bounds.top, bounds.width(), bounds.height());
        }
        appearance();
        layout();
        return 0;
    }
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_SETTINGCHANGE: case WM_THEMECHANGED:
        if (!closing_) appearance();
        return 0;
    case WM_ERASEBKGND:
        paint_chrome(reinterpret_cast<HDC>(wp));
        return 1;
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
        const bool on_card = control == original_label_ || control == translated_label_ || control == definition_label_ ||
            control == result_service_label_ || control == comparison_service_label_ || control == comparison_label_;
        SetTextColor(dc, ink_);
        SetBkColor(dc, result ? field_color_ : (on_card && card_ ? card_color_ : panel_color_));
        return reinterpret_cast<LRESULT>(result ? field_ : (on_card && card_ ? card_ : panel_));
    }
    case WM_NOTIFY:
        if (lp && reinterpret_cast<const NMHDR*>(lp)->code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                const HWND ctrl = draw.hdr.hwndFrom;
                const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
                const bool is_task = std::ranges::find(task_buttons_, ctrl) != task_buttons_.end();
                const bool is_tone = std::ranges::find(tone_buttons_, ctrl) != tone_buttons_.end();
                const bool segmented = is_task || is_tone;
                const bool on_card = ctrl == merge_lines_ || ctrl == split_names_ || ctrl == read_source_ ||
                    ctrl == read_result_ || ctrl == read_word_ || ctrl == hide_definition_;
                const bool primary = ctrl == translate_ || ctrl == replace_;
                const bool active = (ctrl == pin_.control() && pin_.pinned()) ||
                    (ctrl == dark_appearance_ && theme.dark) ||
                    (ctrl == task_buttons_[static_cast<size_t>(task_)]) ||
                    (task_ == TextTask::Polish && ctrl == tone_buttons_[static_cast<size_t>(tone_)]);
                UiGlyph glyph = UiGlyph::None;
                if (ctrl == swap_languages_) glyph = UiGlyph::Swap;
                else if (ctrl == dictionary_menu_) glyph = UiGlyph::Book;
                else if (ctrl == history_button_) glyph = UiGlyph::History;
                else if (ctrl == pin_.control()) glyph = pin_.pinned() ? UiGlyph::PinFilled : UiGlyph::Pin;
                else if (ctrl == dark_appearance_) glyph = theme.dark ? UiGlyph::Sun : UiGlyph::Moon;
                else if (ctrl == read_source_ || ctrl == read_result_ || ctrl == read_word_) glyph = UiGlyph::VolumeOn;
                else if (ctrl == settings_) glyph = UiGlyph::Settings;
                else if (ctrl == copy_) glyph = UiGlyph::Copy;
                else if (ctrl == replace_) glyph = UiGlyph::Check;
                else if (ctrl == clear_) glyph = UiGlyph::Trash;
                const D2D1_COLOR_F surface_bg = segmented ? theme.seg_track_bg : (on_card ? theme.card_bg : theme.canvas_bg);
                if (draw_themed_button_cd(draw, font_, theme, dpi_, surface_bg, primary, active, glyph, &ui_painter_, segmented))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_COMMAND: {
        const auto id = LOWORD(wp), event = HIWORD(wp);
        if (event == EN_CHANGE && reinterpret_cast<HWND>(lp) == source_ && job_ == Job::Idle && !writing_source_) {
            source_before_merge_.reset();
            clear_edit_target();
            source_changed();
        }
        if ((event == CBN_SELCHANGE || event == CBN_SELENDOK) && (id == SourceLanguage || id == TargetLanguage) &&
            (job_ == Job::Idle || job_ == Job::Translation)) {
            if (!accept_language_notification(reinterpret_cast<HWND>(lp), event)) return 0;
            const bool saved = id != TargetLanguage || prefs_.remember_translation_target(language_choice(to_), std::wstring(language_style(to_)));
            source_changed();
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
                clear_edit_target();
                SetFocus(source_);
            }
            return 0;
        }
        case ClearSource: clear_source(); return 0;
        case Service: PostMessageW(host_, translation_settings, 0, 0); return 0;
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
