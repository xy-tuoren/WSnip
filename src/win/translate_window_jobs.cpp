#include "win/translate_window.hpp"

#include "win/shelf_items.hpp"

#include <algorithm>
#include <oleacc.h>

namespace wsnip::win {
std::wstring TranslateWindow::read_edit(HWND window, int limit) const {
    const auto length = std::clamp(GetWindowTextLengthW(window), 0, limit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(static_cast<size_t>(GetWindowTextW(window, value.data(), length + 1)));
    return value;
}

void TranslateWindow::set_busy(bool running) {
    for (auto control : {from_, to_, services_, paste_, settings_}) EnableWindow(control, !running);
    for (const auto control : task_buttons_) if (control) EnableWindow(control, !running);
    if (history_button_) EnableWindow(history_button_, !running);
    if (dictionary_menu_) EnableWindow(dictionary_menu_, !running);
    if (read_word_) EnableWindow(read_word_, !running || job_ == Job::Translation);
    SendMessageW(source_, EM_SETREADONLY, running, 0);
    if (replace_) EnableWindow(replace_, edit_target_ && !running && translated_ready_);
    const bool stop_button = running && job_ == Job::Translation;
    const auto stop_caption = task_ == TextTask::Translate ? prefs_.label(L"停止翻译", L"Stop") : prefs_.label(L"停止处理", L"Stop");
    SetWindowTextW(translate_, stop_button ? stop_caption : task_caption());
    EnableWindow(translate_, job_ == Job::Idle || job_ == Job::Translation);
    update_source_speech();
}

void TranslateWindow::invalidate_result() {
    if (speaking_ == SpeechPart::Result) stop_speech();
    translated_ready_ = false;
    EnableWindow(copy_, FALSE);
    if (replace_) EnableWindow(replace_, FALSE);
    EnableWindow(read_result_, FALSE);
    SetWindowTextW(translated_, L"");
    responses_.clear();
    shown_response_ = 0;
    shown_comparison_ = 1;
    rebuild_result_picker();
}

void TranslateWindow::rebuild_result_picker() {
    const bool multiple = responses_.size() > 1;
    if (!multiple && !result_service_row_) return;
    SendMessageW(result_services_, CB_RESETCONTENT, 0, 0);
    SendMessageW(comparison_services_, CB_RESETCONTENT, 0, 0);
    if (multiple) {
        for (const auto& response : responses_) {
            const auto name = reinterpret_cast<LPARAM>(response.name.c_str());
            SendMessageW(result_services_, CB_ADDSTRING, 0, name);
            SendMessageW(comparison_services_, CB_ADDSTRING, 0, name);
        }
        SendMessageW(result_services_, CB_SETCURSEL, static_cast<WPARAM>(shown_response_), 0);
        SendMessageW(comparison_services_, CB_SETCURSEL, static_cast<WPARAM>(shown_comparison_), 0);
    } else if (GetFocus() == result_services_ || GetFocus() == comparison_services_ || GetFocus() == comparison_) SetFocus(source_);
    result_service_row_ = multiple;
    ShowWindow(result_service_label_, multiple ? SW_SHOWNA : SW_HIDE);
    ShowWindow(result_services_, multiple ? SW_SHOWNA : SW_HIDE);
    layout();
}

void TranslateWindow::show_result(size_t index) {
    if (index >= responses_.size() || shown_response_ == index) return;
    if (speaking_ == SpeechPart::Result) stop_speech();
    const auto previous = shown_response_;
    shown_response_ = index;
    if (shown_comparison_ == index) show_comparison(previous);
    SendMessageW(result_services_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    SetWindowTextW(translated_, responses_[index].text.c_str());
    refresh_result_status();
}

void TranslateWindow::show_comparison(size_t index) {
    if (index >= responses_.size() || shown_comparison_ == index) return;
    shown_comparison_ = index;
    SendMessageW(comparison_services_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    if (comparison_visible_) SetWindowTextW(comparison_, responses_[index].text.c_str());
}

void TranslateWindow::start() {
    if (closing_ || dictionary_dialog_open_) return;
    if (job_ == Job::Translation) { worker_.request_stop(); return; }
    if (job_ != Job::Idle) return;
    if (GetWindowTextLengthW(source_) > translation_text_limit) {
        status(L"原文超过 12,000 字符，请分段处理。", L"Source exceeds 12,000 characters. Try a shorter passage.");
        return;
    }
    auto text = read_edit(source_);
    if (text.find_first_not_of(L" \r\n\t") == text.npos) { status(L"请先输入原文。", L"Enter source text first."); return; }
    auto query = dictionary_menu_ && task_ == TextTask::Translate ? automatic_dictionary_query(text) : std::wstring{};
    auto dictionary = query.empty() ? std::filesystem::path{} : local_dictionary_path();
    const auto& profiles = prefs_.translation_profiles;
    std::vector<NamedTranslationProfile> services;
    if (choose_all_services_) {
        for (const auto& entry : profiles.entries)
            if (supports_text_task(entry.connection.protocol, task_) && entry.connection.enabled && valid_translation_profile(entry.connection))
                services.push_back(entry);
    } else {
        const auto chosen = std::ranges::find_if(profiles.entries, [&](const auto& entry) {
            return chosen_service_ && IsEqualGUID(entry.connection.credential_scope, *chosen_service_);
        });
        const auto& selected = chosen != profiles.entries.end() ? *chosen : profiles.default_service();
        if (selected.connection.enabled && !supports_text_task(selected.connection.protocol, task_)) {
            status(L"此服务只支持翻译，请选择模型服务。", L"This service only translates. Choose a model service.");
            return;
        }
        if (selected.connection.enabled && valid_translation_profile(selected.connection)) services.push_back(selected);
    }
    if (services.empty()) {
        if (!dictionary.empty()) { lookup_word(std::move(dictionary), std::move(query)); return; }
        status(L"请在服务设置中启用翻译并保存接口。", L"Enable and configure translation in Service settings.");
        return;
    }
    const auto current = [](HWND control) { return SendMessageW(control, CB_GETCURSEL, 0, 0); };
    const auto from = current(from_), to = current(to_);
    const auto count = static_cast<LRESULT>(std::size(translation_languages));
    if (from < 0 || from > count || to < 0 || to >= count) return;
    const auto source_language = from == 0 ? L"" : translation_languages[from - 1].en;
    const auto target_language = translation_languages[to].en;
    hide_definition();
    invalidate_result();
    responses_.reserve(services.size());
    for (const auto& service : services)
        responses_.push_back({service.display_name(prefs_.chinese()), {}, {}, false, service.connection.credential_scope});
    rebuild_result_picker();
    job_ = Job::Translation;
    set_busy(true);
    refresh_result_status();
    worker_ = std::jthread([this, window = window_, services = std::move(services), text = std::move(text), source_language,
                           target_language, task = task_, dictionary = std::move(dictionary), query = std::move(query)](std::stop_token stop) {
        std::jthread lookup;
        if (!dictionary.empty()) {
            try {
                lookup = std::jthread([&] {
                    try {
                        auto result = lookup_dictionary(dictionary, query, stop);
                        if (result.status == DictionaryStatus::Match && !stop.stop_requested()) receive_dictionary(std::move(result.entry));
                    } catch (...) {}
                });
            } catch (...) {}
        }
        const auto translate = [&](size_t index) {
            TranslateResult result;
            try {
                result = translate_text(services[index].connection, text, source_language, target_language, stop,
                                        [this, index](std::wstring_view piece) { receive_response(index, piece); }, task);
            } catch (...) {}
            receive_response(index, {}, result);
        };
        if (services.size() == 1) translate(0);
        else {
            std::array<std::jthread, translation_service_limit> requests;
            for (size_t i = 0; i < services.size(); ++i) {
                try { requests[i] = std::jthread([&, i] { translate(i); }); }
                catch (...) { receive_response(i, {}, TranslateResult{}); }
            }
            // Each request uses the coordinator's stop token, so Stop or Close reaches every service.
        }
        if (lookup.joinable()) lookup.join();
        PostMessageW(window, worker_done, 0, 0);
    });
}

void TranslateWindow::copy() {
    if (!translated_ready_) return;
    if (!copy_text(window_, responses_[shown_response_].text)) {
        status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    } else if (preview_ && !pin_.pinned()) {
        close();
        pin_.notify_copy(notice_, prefs_, L"已复制译文", L"Translation copied");
    } else if (task_ == TextTask::Translate) status(L"已复制译文", L"Translation copied");
    else status(L"已复制结果", L"Result copied");
}

void TranslateWindow::update_source_speech() {
    EnableWindow(read_source_, (job_ == Job::Idle || job_ == Job::Translation) && GetWindowTextLengthW(source_) > 0);
}

void TranslateWindow::set_speaking(SpeechPart part) {
    if (speaking_ == part) return;
    speaking_ = part;
    SetWindowTextW(read_source_, part == SpeechPart::Source ? prefs_.label(L"停止朗读原文", L"Stop reading source")
                                                            : prefs_.label(L"朗读原文", L"Read source"));
    const bool translation = task_ == TextTask::Translate;
    const auto result_caption = translation ? prefs_.label(L"朗读译文", L"Read translation") : prefs_.label(L"朗读结果", L"Read result");
    const auto stop_caption = translation ? prefs_.label(L"停止朗读译文", L"Stop reading translation") : prefs_.label(L"停止朗读结果", L"Stop reading result");
    SetWindowTextW(read_result_, part == SpeechPart::Result ? stop_caption : result_caption);
    if (read_word_) SetWindowTextW(read_word_, part == SpeechPart::Headword ? prefs_.label(L"停止朗读", L"Stop reading")
                                                                          : prefs_.label(L"朗读词条", L"Read word"));
}

void TranslateWindow::stop_speech() {
    speech_.stop();
    set_speaking(SpeechPart::None);
}

void TranslateWindow::read_aloud(SpeechPart part) {
    const bool source = part == SpeechPart::Source;
    const bool headword = part == SpeechPart::Headword;
    const auto button = headword ? read_word_ : source ? read_source_ : read_result_;
    if (closing_ || !IsWindowEnabled(button) || (headword && dictionary_word_.empty())) return;
    if (speaking_ == part) { stop_speech(); return; }
    stop_speech();
    // Corrected text stays in the source language. The optional summary can use a different language.
    const bool use_source_language = headword || source || task_ == TextTask::Correct;
    const auto index = SendMessageW(use_source_language ? from_ : to_, CB_GETCURSEL, 0, 0) - (use_source_language ? 1 : 0);
    const auto* language = index >= 0 && index < static_cast<LRESULT>(std::size(translation_languages))
        ? translation_languages[index].tag : nullptr;
    const auto text = headword ? dictionary_word_ : source ? read_edit(source_) : read_edit(translated_, result_edit_limit);
    switch (speech_.start(window_, speech_event, text, language)) {
    case SpeechStart::Started: set_speaking(part); break;
    case SpeechStart::Empty: status(L"请先输入原文。", L"Enter source text first."); break;
    case SpeechStart::NoVoice:
        status(L"找不到当前语言的 Windows 桌面语音。", L"No Windows desktop voice is installed for this language."); break;
    case SpeechStart::Failed:
        status(L"无法开始朗读。", L"Couldn't start reading aloud."); break;
    }
}

void TranslateWindow::receive_response(size_t index, std::wstring_view text, std::optional<TranslateResult> result) {
    std::scoped_lock lock(chunks_mutex_);
    auto& pending = pending_[index];
    if (result) pending.result = result;
    else pending.text.append(text);
    if (!pending_notified_) pending_notified_ = PostMessageW(window_, new_text, 0, 0) != FALSE;
}

void TranslateWindow::drain() {
    if (job_ != Job::Translation) return;
    std::array<PendingResponse, translation_service_limit> batch;
    {
        std::scoped_lock lock(chunks_mutex_);
        pending_.swap(batch);
        pending_notified_ = false;
    }
    for (size_t i = 0; i < responses_.size(); ++i) {
        auto& response = responses_[i];
        auto& update = batch[i];
        const bool visible = i == shown_response_;
        if (!update.text.empty()) {
            std::wstring normalized;
            normalized.reserve(update.text.size());
            for (const auto ch : update.text) {
                if (ch == L'\n' && !response.previous_cr) normalized += L'\r';
                normalized += ch;
                response.previous_cr = ch == L'\r';
            }
            HWND edit = nullptr;
            if (!closing_) {
                if (visible) edit = translated_;
                else if (comparison_visible_ && i == shown_comparison_) edit = comparison_;
            }
            if (edit) {
                SendMessageW(edit, EM_SETSEL, response.text.size(), response.text.size());
                SendMessageW(edit, EM_SETREADONLY, FALSE, 0);
                SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(normalized.c_str()));
                SendMessageW(edit, EM_SETREADONLY, TRUE, 0);
            }
            response.text += normalized;
        }
        if (update.result) {
            response.result = update.result;
            if (visible && !closing_) refresh_result_status();
        }
    }
}

void TranslateWindow::finished() {
    if (!worker_.joinable()) return;
    const bool stopped = worker_.get_stop_token().stop_requested();
    worker_.join();
    if (job_ == Job::Translation) {
        drain();
        drain_dictionary();
        remember_history();
    }
    if (closing_) { PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    if (job_ == Job::Ocr) {
        const bool empty = selection_.empty();
        const bool over_limit = selection_.size() > translation_text_limit;
        const bool focus_source = GetFocus() == close_;
        SetWindowTextW(source_, selection_.c_str());
        std::wstring{}.swap(selection_);
        job_ = Job::Idle;
        set_busy(false);
        if (focus_source) SetFocus(source_);
        if (ocr_status_ == OcrStatus::Unavailable)
            status(L"识字语言不可用，可输入原文。", L"OCR language unavailable. You can enter the source text.");
        else if (ocr_status_ != OcrStatus::Complete)
            status(L"未能识字，可输入原文。", L"Couldn't recognize text. You can enter the source text.");
        else if (empty)
            status(L"未找到文字，可输入原文。", L"No text found. You can enter the source text.");
        else if (over_limit)
            status(L"原文超过 12,000 字符，请分段翻译。", L"Source exceeds 12,000 characters. Translate a shorter passage.");
        else status(L"已离线识字，核对原文后点击翻译。", L"OCR complete. Review the source text, then choose Translate.");
        return;
    }
    if (job_ == Job::Replacement) { finish_replacement(); return; }
    if (job_ == Job::Dictionary) { finish_dictionary_lookup(); return; }
    if (job_ == Job::Selection) {
        job_ = Job::Idle;
        const auto hint = selection_.empty();
        SetWindowTextW(source_, selection_.c_str());
        if (pending_edit_) {
            edit_target_ = std::move(pending_edit_);
            pending_edit_.reset();
            ShowWindow(replace_, SW_SHOWNA);
            layout();
        }
        update_source_speech();
        selection_.clear();
        selection_.shrink_to_fit();
        if (hint && translate_selection_on_open_)
            status(L"选区已变化，请重新划词。", L"The selection changed. Select the text again.");
        else if (hint) status(L"未取得选区，可输入或粘贴原文。", L"No selection available. Enter or paste source text.");
        else status(L"已读取选区。点击开始翻译。", L"Selection loaded. Choose Translate to continue.");
        activate();
        if (!hint && translate_selection_on_open_) start();
        return;
    }
    job_ = Job::Idle;
    set_busy(false);
    for (auto& response : responses_)
        if (!response.result) response.result = TranslateResult{stopped ? TranslateStatus::Canceled : TranslateStatus::Network};
    refresh_result_status();
}

void TranslateWindow::remember_history() {
    if (!history_button_) return;
    TranslationHistoryEntry entry;
    for (const auto& response : responses_) {
        if (response.result && response.result->status == TranslateStatus::Complete)
            entry.results.push_back({response.profile, response.name, response.text});
    }
    if (entry.results.empty()) return;
    entry.source = read_edit(source_);
    entry.task = task_;
    entry.from = static_cast<int>(SendMessageW(from_, CB_GETCURSEL, 0, 0));
    entry.to = static_cast<int>(SendMessageW(to_, CB_GETCURSEL, 0, 0));
    history_->record(std::move(entry));
}

void TranslateWindow::refresh_result_status() {
    if (responses_.empty()) return;
    const auto& response = responses_[shown_response_];
    const auto result = response.result;
    translated_ready_ = result && result->status == TranslateStatus::Complete && response.text.find_first_not_of(L" \t\r\n") != response.text.npos;
    EnableWindow(copy_, translated_ready_);
    if (replace_) EnableWindow(replace_, translated_ready_ && edit_target_ && job_ == Job::Idle);
    EnableWindow(read_result_, translated_ready_);
    const bool translation = task_ == TextTask::Translate;
    if (translated_ready_) {
        if (translation) status(L"翻译完成", L"Translation complete");
        else status(L"处理完成", L"Task complete");
        return;
    }
    if (!result) {
        if (translation) status(L"正在翻译…", L"Translating…");
        else status(L"正在处理…", L"Processing…");
        return;
    }
    switch (result->status) {
    case TranslateStatus::Canceled:
        if (translation) status(L"翻译已停止", L"Translation stopped");
        else status(L"处理已停止", L"Task stopped");
        break;
    case TranslateStatus::InvalidProfile: case TranslateStatus::Disabled:
        status(L"请检查翻译服务设置。", L"Check the translation service settings."); break;
    case TranslateStatus::HttpError: {
        const auto caption = std::wstring(prefs_.label(L"服务返回 HTTP ", L"Service returned HTTP ")) + std::to_wstring(result->http_status);
        SetWindowTextW(status_, caption.c_str());
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
        break;
    }
    case TranslateStatus::Limit: status(L"结果超出限制，请分段处理。", L"Result exceeded the size limit. Try a shorter passage."); break;
    case TranslateStatus::InvalidResponse: case TranslateStatus::Complete:
        status(L"未收到完整结果。", L"The service did not return a complete result."); break;
    case TranslateStatus::Network: status(L"无法连接翻译服务。", L"Couldn't reach the translation service."); break;
    case TranslateStatus::OfflineUnavailable:
        status(L"离线翻译不可用，请检查组件和语言包。", L"Offline translation unavailable. Check the component and language pack."); break;
    case TranslateStatus::UnsupportedLanguage:
        status(L"请选择当前服务支持的翻译语种。", L"Choose a language pair supported by this service."); break;
    }
}

} // namespace wsnip::win
