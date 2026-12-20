#include "win/translate_window.hpp"
#include "win/language_picker.hpp"

#include <algorithm>

namespace wsnip::win {
namespace {
constexpr UINT clear_history = 100;

std::wstring menu_preview(std::wstring_view text, size_t limit) {
    const auto first = text.find_first_not_of(L" \r\n\t");
    if (first == text.npos) return {};
    text.remove_prefix(first);
    const bool longer = text.size() > limit;
    size_t count = std::min(limit, text.size());
    if (longer && text[count - 1] >= 0xd800 && text[count - 1] <= 0xdbff) --count;
    std::wstring result;
    for (const auto ch : text.substr(0, count)) {
        if (ch == L'&') result += L'&';
        if (ch < L' ') {
            if (!result.empty() && result.back() != L' ') result += L' ';
        } else result += ch;
    }
    if (longer) result += L'…';
    return result;
}
} // namespace

void TranslateWindow::show_history() {
    if (!history_ || closing_ || job_ != Job::Idle) return;
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    const auto entries = history_->entries();
    if (entries.empty()) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, prefs_.label(L"暂无翻译记录", L"No translation history"));
    } else {
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            std::wstring caption;
            if (entry.task == TextTask::Polish) {
                caption = prefs_.label(L"润色 · ", L"Polish · ");
                caption += tone_caption(entry.tone);
                caption += L"  ·  ";
            }
            caption += menu_preview(entry.source, 32) + L"  ·  " + menu_preview(entry.results.front().text, 27);
            AppendMenuW(menu, MF_STRING, i + 1, caption.c_str());
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, clear_history, prefs_.label(L"清空翻译历史", L"Clear translation history"));
    }
    RECT anchor{};
    GetWindowRect(history_button_, &anchor);
    TPMPARAMS avoid{sizeof(avoid), anchor};
    const auto owner = window_;
    const auto choice = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
                                                           anchor.right, anchor.bottom, owner, &avoid));
    DestroyMenu(menu);
    if (!choice || GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)) return;
    if (closing_ || job_ != Job::Idle) return;
    if (choice == clear_history) {
        history_->clear();
        status(L"翻译历史已清空", L"Translation history cleared");
    } else if (choice <= history_->entries().size()) {
        restore_history(history_->entries()[choice - 1]);
    }
}

void TranslateWindow::restore_history(const TranslationHistoryEntry& entry) {
    stop_speech();
    clear_edit_target();
    select_task(entry.task);
    if (entry.task == TextTask::Polish) select_tone(entry.tone);
    set_language_choice(from_, entry.from);
    set_language_choice(to_, entry.to, entry.style);
    source_before_merge_.reset();
    write_source(entry.source);

    const auto& profiles = prefs_.translation_profiles;
    const auto wanted = chosen_service_.value_or(profiles.default_service().connection.credential_scope);
    responses_.reserve(entry.results.size());
    for (const auto& result : entry.results) {
        if (!choose_all_services_ && IsEqualGUID(result.profile, wanted)) shown_response_ = responses_.size();
        responses_.push_back({result.name, result.text, TranslateResult{TranslateStatus::Complete}, false, result.profile});
    }
    shown_comparison_ = shown_response_ == 0 ? 1 : 0;
    rebuild_result_picker();
    SetWindowTextW(translated_, responses_[shown_response_].text.c_str());
    refresh_result_status();
    status(L"已载入翻译历史", L"Loaded from translation history");
}

} // namespace wsnip::win
