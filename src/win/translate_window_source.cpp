#include "win/translate_window.hpp"
#include "win/language_picker.hpp"

#include "core/translation_text.hpp"
#include "win/translation_direction.hpp"

namespace wsnip::win {
namespace {
std::wstring edit_line_endings(std::wstring_view text) {
    // Classic multiline EDIT controls display line breaks as CRLF.
    std::wstring raw;
    raw.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' || text[i] == L'\n') {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            raw += L"\r\n";
        } else raw += text[i];
    }
    return raw;
}
} // namespace

void TranslateWindow::update_source_counter() {
    if (!original_label_ || !source_) return;
    const int length = GetWindowTextLengthW(source_);
    std::wstring label = prefs_.label(L"原文", L"Source text");
    if (length > 0) {
        if (prefs_.chinese()) label += L"（" + std::to_wstring(length) + L" 字）";
        else label += L" (" + std::to_wstring(length) + L")";
    }
    SetWindowTextW(original_label_, label.c_str());
    if (clear_) EnableWindow(clear_, job_ == Job::Idle && (length > 0 || !responses_.empty()));
}

void TranslateWindow::clear_source() {
    if (closing_ || job_ != Job::Idle) return;
    reset_selection_prompt();
    session_cache_.clear();
    source_before_merge_.reset();
    clear_edit_target();
    write_source(L"");
    task_hint();
    SetFocus(source_);
}

void TranslateWindow::source_changed() {
    // Keep session_cache_ across source edits and task switches; cleared only on Clear or close().
    stop_speech();
    hide_definition();
    invalidate_result();
    update_source_speech();
    update_editor_scrollbar(source_);
    // Most edits leave the number of visible lines unchanged. Avoid relaying out
    // and repainting all the other controls on every keystroke.
    if (fitted_input_height_ && !fit_pending_ && preferred_input_height() != fitted_input_height_)
        request_fit();
}

void TranslateWindow::write_source(const std::wstring& text) {
    writing_source_ = true;
    SetWindowTextW(source_, text.c_str());
    writing_source_ = false;
    // A multiline EDIT does not send EN_CHANGE for WM_SETTEXT.
    source_changed();
}

bool TranslateWindow::load_source(std::wstring text) {
    auto raw = edit_line_endings(text);
    auto merged = SendMessageW(merge_lines_, BM_GETCHECK, 0, 0) == BST_CHECKED ? merge_translation_lines(raw) : raw;
    if (std::max(raw.size(), merged.size()) > translation_text_limit) {
        status(L"原文超过 12,000 字符，请分段处理。", L"Source exceeds 12,000 characters. Try a shorter passage.");
        return false;
    }
    source_before_merge_.reset();
    if (raw != merged) source_before_merge_ = std::move(raw);
    write_source(merged);
    return true;
}

void TranslateWindow::toggle_merge_lines() {
    if (closing_ || (job_ != Job::Idle && job_ != Job::Translation)) return;
    auto current = read_edit(source_);
    const bool merging = SendMessageW(merge_lines_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool restore = !merging && source_before_merge_.has_value();
    const auto next = merging ? merge_translation_lines(current) : source_before_merge_.value_or(current);
    if (GetWindowTextLengthW(source_) > translation_text_limit || next.size() > translation_text_limit) {
        SendMessageW(merge_lines_, BM_SETCHECK, merging ? BST_UNCHECKED : BST_CHECKED, 0);
        status(L"排版后超过 12,000 字符，请分段处理。", L"Formatted text exceeds 12,000 characters. Try a shorter passage.");
        return;
    }
    const bool previous = prefs_.merge_translation_line_breaks;
    prefs_.merge_translation_line_breaks = merging;
    if (!prefs_.save()) {
        prefs_.merge_translation_line_breaks = previous;
        SendMessageW(merge_lines_, BM_SETCHECK, merging ? BST_UNCHECKED : BST_CHECKED, 0);
        status(L"无法保存合并断行设置。", L"Couldn't save the merge lines setting.");
        return;
    }
    if (!restore && current.find_first_not_of(L" \r\n\t") == current.npos) return;
    if (merging && next != current) source_before_merge_ = std::move(current);
    else source_before_merge_.reset();
    write_source(next);
    rerun_current_source();
}

void TranslateWindow::split_identifiers() {
    if (closing_ || (job_ != Job::Idle && job_ != Job::Translation)) return;
    const auto current = read_edit(source_);
    const auto split = split_code_identifiers(current);
    if (GetWindowTextLengthW(source_) > translation_text_limit || split.size() > translation_text_limit) {
        status(L"拆词后超过 12,000 字符，请分段处理。", L"Split text exceeds 12,000 characters. Try a shorter passage.");
        return;
    }
    if (split == current) return;
    source_before_merge_.reset();
    write_source(split);
    rerun_current_source();
}

void TranslateWindow::swap_languages() {
    if (!language_style(to_).empty()) {
        status(L"自定义目标风格不支持直接互换，请先选标准语种。", L"Choose a standard language before swapping a custom target.");
        return;
    }
    if (closing_ || (job_ != Job::Idle && job_ != Job::Translation)) return;
    const auto sample = read_edit(source_);
    const auto from = language_choice(from_);
    const auto to = language_choice(to_);
    const auto direction = resolve_text_direction(from, to, sample);
    if (!direction) return;
    std::optional<std::wstring> promoted;
    if (translated_ready_) {
        const std::wstring_view result = responses_[shown_response_].text;
        const auto first = result.find_first_not_of(L" \t\r\n");
        if (first != result.npos) {
            promoted = edit_line_endings(result.substr(first, result.find_last_not_of(L" \t\r\n") - first + 1));
            if (promoted->size() > translation_text_limit) {
                status(L"译文超过 12,000 字符，请分段互译。", L"The result exceeds 12,000 characters. Swap a shorter passage.");
                return;
            }
        }
    }
    const auto reverse = direction->swapped();
    set_language_choice(from_, reverse.source + 1);
    set_language_choice(to_, reverse.target);
    if (promoted) {
        source_before_merge_.reset();
        write_source(*promoted);
    } else source_changed();
    layout();
    rerun_current_source();
}

void TranslateWindow::rerun_current_source() {
    if (closing_) return;
    if (job_ == Job::Translation) {
        rerun_pending_ = true;
        worker_.request_stop();
        status(L"正在按当前选项重新处理…", L"Restarting with the current options…");
    } else if (job_ == Job::Idle) {
        if (read_edit(source_).find_first_not_of(L" \r\n\t") == std::wstring::npos) task_hint();
        else start();
    }
}

} // namespace wsnip::win
