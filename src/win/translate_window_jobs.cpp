#include "win/translate_window.hpp"
#include "win/language_picker.hpp"
#include "win/markdown_richedit.hpp"

#include "win/shelf_items.hpp"
#include "win/translation_direction.hpp"

#include <algorithm>
#include <cwchar>
#include <oleacc.h>

namespace wsnip::win {
std::wstring TranslateWindow::read_edit(HWND window, int limit) const {
    const auto length = std::clamp(GetWindowTextLengthW(window), 0, limit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(static_cast<size_t>(GetWindowTextW(window, value.data(), length + 1)));
    return value;
}

void TranslateWindow::set_busy(bool running) {
    for (auto control : {services_, paste_, clear_, settings_}) if (control) EnableWindow(control, !running);
    for (auto control : {from_, to_, swap_languages_, merge_lines_, split_names_}) EnableWindow(control, !running || job_ == Job::Translation);
    for (const auto control : tone_buttons_) EnableWindow(control, !running || job_ == Job::Translation);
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
    InvalidateRect(translate_, nullptr, TRUE);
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

void TranslateWindow::render_visible_results() {
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    if (shown_response_ < responses_.size()) {
        render_markdown_to_edit(translated_, responses_[shown_response_].text, theme, dpi_);
    } else if (translated_) {
        SetWindowTextW(translated_, L"");
    }
    if (comparison_visible_ && shown_comparison_ < responses_.size()) {
        render_markdown_to_edit(comparison_, responses_[shown_comparison_].text, theme, dpi_);
    }
}

bool TranslateWindow::restore_cached_service(GUID profile) {
    const auto current_source = read_edit(source_);
    if (current_source.find_first_not_of(L" \r\n\t") == current_source.npos) return false;
    const int from = language_choice(from_);
    const int to = language_choice(to_);
    const std::wstring style(language_style(to_));
    const auto it = std::ranges::find_if(session_cache_, [&](const SessionCacheEntry& entry) {
        return IsEqualGUID(entry.profile, profile) && entry.task == task_ && entry.tone == tone_ &&
               entry.from == from && entry.to == to && entry.style == style && entry.source == current_source;
    });
    if (it == session_cache_.end()) return false;
    responses_.clear();
    responses_.push_back(it->response);
    shown_response_ = 0;
    shown_comparison_ = 1;
    rebuild_result_picker();
    render_visible_results();
    refresh_result_status();
    return true;
}

void TranslateWindow::show_result(size_t index) {
    if (index >= responses_.size() || shown_response_ == index) return;
    if (speaking_ == SpeechPart::Result) stop_speech();
    const auto previous = shown_response_;
    shown_response_ = index;
    if (shown_comparison_ == index) show_comparison(previous);
    SendMessageW(result_services_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    render_markdown_to_edit(translated_, responses_[index].text, UiTheme::load(prefs_.appearance, prefs_.surface_style), dpi_);
    refresh_result_status();
}

void TranslateWindow::show_comparison(size_t index) {
    if (index >= responses_.size() || shown_comparison_ == index) return;
    shown_comparison_ = index;
    SendMessageW(comparison_services_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    if (comparison_visible_)
        render_markdown_to_edit(comparison_, responses_[index].text, UiTheme::load(prefs_.appearance, prefs_.surface_style), dpi_);
}

void TranslateWindow::start() {
    if (closing_ || dictionary_dialog_open_) return;
    if (job_ == Job::Translation) { rerun_pending_ = false; worker_.request_stop(); return; }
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
        if (!choose_all_services_ && !chosen_service_) {
            if (const auto reason = unready_default_service_reason(profiles, prefs_.chinese(), task_)) {
                status(reason->c_str(), reason->c_str());
                return;
            }
        }
        status(L"请在服务设置中启用翻译并保存接口。", L"Enable and configure translation in Service settings.");
        return;
    }
    std::optional<NamedTranslationProfile> backup;
    if (!choose_all_services_)
        if (const auto* alternate = profiles.backup_for(services.front(), task_)) backup = *alternate;
    const auto from = language_choice(from_);
    const auto to = language_choice(to_);
    const auto direction = resolve_text_direction(from, to, text);
    if (!direction) return;
    const auto source_language = from == 0 || task_ == TextTask::Polish ? L"" : translation_languages[direction->source].en;
    const auto target_language = text_task_target(task_, to == automatic_translation_target, prefs_.chinese(),
                                                  translation_languages[direction->target].en);
    hide_definition();
    invalidate_result();
    responses_.reserve(services.size());
    for (const auto& service : services)
        responses_.push_back({service.display_name(prefs_.chinese()), {}, {}, false, service.connection.credential_scope});
    rebuild_result_picker();
    translation_started_ = GetTickCount64();
    last_stream_markdown_ = 0;
    job_ = Job::Translation;
    set_busy(true);
    refresh_result_status();
    worker_ = std::jthread([this, window = window_, services = std::move(services), text = std::move(text), source_language,
                           target_language, style = std::wstring(language_style(to_)), task = task_, tone = tone_, dictionary = std::move(dictionary), query = std::move(query),
                           backup = std::move(backup), chinese = prefs_.chinese()](std::stop_token stop) {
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
        run_translation_requests(services, text, source_language, target_language, task, stop,
            [this, chinese](size_t index, TranslationRequestEvent event) { receive_response(index, event, chinese); },
            backup ? &*backup : nullptr, style, tone);
        if (lookup.joinable()) lookup.join();
        PostMessageW(window, worker_done, 0, 0);
    });
}

void TranslateWindow::copy() {
    if (!translated_ready_) return;
    const bool copied = copy_text(window_, responses_[shown_response_].text);
    const auto message = !copied ? prefs_.label(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.")
                       : task_ == TextTask::Translate ? prefs_.label(L"已复制译文", L"Translation copied")
                       : task_ == TextTask::Polish ? prefs_.label(L"已复制润色结果", L"Polished text copied")
                       : task_ == TextTask::Correct ? prefs_.label(L"已复制纠错结果", L"Corrections copied")
                       : prefs_.label(L"已复制解释", L"Explanation copied");
    if (selection_prompt_.active() && !selection_prompt_.expanded()) {
        if (SetTimer(window_, copy_feedback_timer, 1400, nullptr)) {
            if (!status_after_copy_) status_after_copy_ = read_edit(status_, 512);
        } else end_copy_feedback();
        layout();
    }
    show_status(message);
}

void TranslateWindow::update_source_speech() {
    EnableWindow(read_source_, (job_ == Job::Idle || job_ == Job::Translation) && GetWindowTextLengthW(source_) > 0);
    update_source_counter();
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
    const bool use_source_language = headword || source || task_ == TextTask::Correct ||
                                     (task_ == TextTask::Polish && language_choice(to_) == automatic_translation_target);
    auto index = language_choice(use_source_language ? from_ : to_) - (use_source_language ? 1 : 0);
    if (use_source_language && task_ == TextTask::Polish) index = -1; // Detect speech from the actual text while the source picker is hidden.
    if (!use_source_language && index == automatic_translation_target) {
        const auto from = language_choice(from_);
        if (task_ == TextTask::Explain) index = prefs_.chinese() ? 0 : 1;
        else if (const auto direction = resolve_text_direction(from, automatic_translation_target, read_edit(source_))) index = direction->target;
    }
    const auto* language = index >= 0 && index < static_cast<LRESULT>(std::size(translation_languages))
        ? translation_languages[index].tag : nullptr;
    const auto text = headword ? dictionary_word_ : source ? read_edit(source_) : read_edit(translated_, result_edit_limit);
    switch (speech_.start(window_, speech_event, text, language, prefs_.preferred_speech_voice)) {
    case SpeechStart::Started: set_speaking(part); break;
    case SpeechStart::Empty: status(L"请先输入原文。", L"Enter source text first."); break;
    case SpeechStart::NoVoice:
        status(L"找不到当前语言的 Windows 桌面语音。", L"No Windows desktop voice is installed for this language."); break;
    case SpeechStart::Failed:
        status(L"无法开始朗读。", L"Couldn't start reading aloud."); break;
    }
}

void TranslateWindow::receive_response(size_t index, TranslationRequestEvent event, bool chinese) {
    std::scoped_lock lock(chunks_mutex_);
    pending_[index].receive(event, chinese);
    if (!pending_notified_) pending_notified_ = PostMessageW(window_, new_text, 0, 0) != FALSE;
}

void TranslateWindow::drain() {
    if (job_ != Job::Translation) return;
    std::array<TranslationUpdateBatch, translation_service_limit> batch;
    {
        std::scoped_lock lock(chunks_mutex_);
        pending_.swap(batch);
        pending_notified_ = false;
    }
    for (size_t i = 0; i < responses_.size(); ++i) {
        auto& response = responses_[i];
        auto& update = batch[i];
        const bool visible = i == shown_response_;
        HWND edit = nullptr;
        if (!closing_) {
            if (visible) edit = translated_;
            else if (comparison_visible_ && i == shown_comparison_) edit = comparison_;
        }
        if (update.reset) {
            response.text.clear();
            response.previous_cr = false;
            if (edit) SetWindowTextW(edit, L"");
        }
        if (!update.text.empty()) {
            std::wstring normalized;
            normalized.reserve(update.text.size());
            for (const auto ch : update.text) {
                if (ch == L'\n' && !response.previous_cr) normalized += L'\r';
                normalized += ch;
                response.previous_cr = ch == L'\r';
            }
            response.text += normalized;
            if (edit) {
                const bool has_markdown = response.text.find(L"**") != std::wstring::npos ||
                    response.text.find(L'`') != std::wstring::npos ||
                    response.text.find(L"# ") != std::wstring::npos ||
                    response.text.find(L"\n- ") != std::wstring::npos ||
                    response.text.find(L"\n> ") != std::wstring::npos;
                const ULONGLONG now = GetTickCount64();
                if (has_markdown && now - last_stream_markdown_ >= 120) {
                    last_stream_markdown_ = now;
                    render_markdown_to_edit(edit, response.text, UiTheme::load(prefs_.appearance, prefs_.surface_style), dpi_);
                } else {
                    const auto end = GetWindowTextLengthW(edit);
                    SendMessageW(edit, EM_SETSEL, end, end);
                    SendMessageW(edit, EM_SETREADONLY, FALSE, 0);
                    SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(normalized.c_str()));
                    SendMessageW(edit, EM_SETREADONLY, TRUE, 0);
                }
            }
        }
        if (update.result) {
            if (!update.backup_name.empty()) {
                response.profile = update.backup_id;
                response.name = std::move(update.backup_name);
                response.used_backup = true;
            }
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
        if (!closing_) {
            render_visible_results();
            // Cache completed responses within this window session so switching services avoids redundant requests.
            const auto current_source = read_edit(source_);
            const int from = language_choice(from_);
            const int to = language_choice(to_);
            const std::wstring style(language_style(to_));
            for (const auto& r : responses_) {
                if (!r.result || r.result->status != TranslateStatus::Complete || r.text.empty()) continue;
                std::erase_if(session_cache_, [&](const SessionCacheEntry& e) {
                    return IsEqualGUID(e.profile, r.profile) && e.task == task_ && e.tone == tone_ &&
                           e.from == from && e.to == to && e.style == style && e.source == current_source;
                });
                if (session_cache_.size() >= 64) session_cache_.erase(session_cache_.begin());
                session_cache_.push_back({r.profile, task_, tone_, from, to, style, current_source, r});
            }
        }
        if (task_ == TextTask::Translate && record_source_language_ && !source_app_key_.empty()) {
            const bool any_ok = std::ranges::any_of(responses_, [](const Response& r) {
                return r.result && r.result->status == TranslateStatus::Complete &&
                       r.text.find_first_not_of(L" \t\r\n") != r.text.npos;
            });
            if (any_ok) {
                const int from = language_choice(from_);
                std::string code;
                if (from > 0 && from <= automatic_translation_target) {
                    code = normalize_language_code(translation_languages[from - 1].codes.standard);
                } else {
                    code = detect_reliable_source_language(read_edit(source_));
                }
                if (!code.empty()) record_source_language_(source_app_key_, code);
            }
        }
    }
    if (closing_) { PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    if (job_ == Job::Replacement) { finish_replacement(); return; }
    if (job_ == Job::Dictionary) { finish_dictionary_lookup(); return; }
    if (job_ == Job::Selection) {
        job_ = Job::Idle;
        const auto hint = selection_.empty();
        const bool loaded = load_source(std::move(selection_));
        if (loaded && pending_edit_) {
            edit_target_ = std::move(pending_edit_);
            ShowWindow(replace_, SW_SHOWNA);
            layout();
        }
        pending_edit_.reset();
        activate();
        if (loaded && !hint && pending_selection_app_ && prefs_.selection_bubble && IsWindowVisible(window_) &&
            IsWindow(selection_window_)) {
            DWORD process{};
            GetWindowThreadProcessId(selection_window_, &process);
            if (selection_app(process) == pending_selection_app_ &&
                selection_prompt_.bind(window_, selection_window_, std::move(*pending_selection_app_),
                                       restored_menu_text_, prefs_.chinese())) layout();
        }
        pending_selection_app_.reset();
        if (!loaded) return;
        if (hint && translate_selection_on_open_)
            status(L"选区已变化，请重新划词。", L"The selection changed. Select the text again.");
        else if (hint) status(L"未取得选区，可输入或粘贴原文。", L"No selection available. Enter or paste source text.");
        else status(L"已读取选区。点击开始翻译。", L"Selection loaded. Choose Translate to continue.");
        if (!hint && translate_selection_on_open_) start();
        return;
    }
    job_ = Job::Idle;
    set_busy(false);
    if (rerun_pending_) {
        rerun_pending_ = false;
        rerun_current_source();
        return;
    }
    if (stopped && responses_.empty()) { status(L"处理已停止", L"Processing stopped"); return; }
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
    if (task_ == TextTask::Polish) entry.tone = tone_;
    entry.from = language_choice(from_);
    entry.to = language_choice(to_);
    entry.style = language_style(to_);
    history_->record(std::move(entry));
}

void TranslateWindow::refresh_result_status() {
    if (responses_.empty()) return;
    const auto& response = responses_[shown_response_];
    const auto result = response.result;
    translated_ready_ = result && result->status == TranslateStatus::Complete && response.text.find_first_not_of(L" \t\r\n") != response.text.npos;
    InvalidateRect(translate_, nullptr, TRUE);
    EnableWindow(copy_, translated_ready_);
    if (replace_) EnableWindow(replace_, translated_ready_ && edit_target_ && job_ == Job::Idle);
    EnableWindow(read_result_, translated_ready_);
    const bool translation = task_ == TextTask::Translate;
    if (translated_ready_) {
        std::wstring base;
        if (response.used_backup) base = prefs_.label(L"已由备用服务完成", L"Completed by the backup service");
        else if (translation) base = prefs_.label(L"翻译完成", L"Translation complete");
        else if (task_ == TextTask::Polish) base = prefs_.label(L"润色完成", L"Polishing complete");
        else if (task_ == TextTask::Correct) base = prefs_.label(L"纠错完成", L"Proofreading complete");
        else base = prefs_.label(L"解释完成", L"Explanation complete");
        if (translation_started_ && job_ == Job::Idle) {
            const ULONGLONG elapsed = GetTickCount64() - translation_started_;
            wchar_t timing[32]{};
            if (elapsed >= 1000) swprintf_s(timing, L" · %.1fs", static_cast<double>(elapsed) / 1000.0);
            else if (elapsed > 0) swprintf_s(timing, L" · %llu ms", elapsed);
            base += timing;
        }
        status(base.c_str(), base.c_str());
        return;
    }
    if (!result) {
        if (translation) status(L"正在翻译…", L"Translating…");
        else if (task_ == TextTask::Polish) status(L"正在润色…", L"Polishing…");
        else if (task_ == TextTask::Correct) status(L"正在纠错…", L"Proofreading…");
        else status(L"正在解释…", L"Explaining…");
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
        status(caption.c_str(), caption.c_str());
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
