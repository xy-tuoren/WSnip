#include "win/translate_window.hpp"

#include "core/translation_text.hpp"

namespace wsnip::win {

void TranslateWindow::source_changed() {
    stop_speech();
    hide_definition();
    invalidate_result();
    update_source_speech();
}

void TranslateWindow::write_source(const std::wstring& text) {
    writing_source_ = true;
    SetWindowTextW(source_, text.c_str());
    writing_source_ = false;
    // A multiline EDIT does not send EN_CHANGE for WM_SETTEXT.
    source_changed();
}

bool TranslateWindow::load_source(std::wstring text) {
    // UI Automation and clipboard providers can use CR, LF or CRLF. A classic
    // multiline EDIT needs CRLF both for display and for restoring its snapshot.
    std::wstring raw;
    raw.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r' || text[i] == L'\n') {
            if (text[i] == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            raw += L"\r\n";
        } else raw += text[i];
    }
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
    translate_formatted_source(next);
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
    translate_formatted_source(split);
}

void TranslateWindow::translate_formatted_source(const std::wstring& text) {
    if (job_ == Job::Translation) {
        retranslate_after_format_ = true;
        worker_.request_stop();
        status(L"正在按新原文重新处理…", L"Restarting with the updated source…");
    }
    write_source(text);
    if (job_ == Job::Idle) {
        if (text.empty()) task_hint();
        else start();
    }
}

} // namespace wsnip::win
