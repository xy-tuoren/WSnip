#include "win/ocr_window.hpp"

#include "core/formula.hpp"
#include "win/diagnostic_log.hpp"

#include <algorithm>
#include <bit>
#include <type_traits>
#include <utility>

namespace wsnip::win {
namespace {
bool same_model(const TranslationProfile& a, const TranslationProfile& b) {
    return IsEqualGUID(a.credential_scope, b.credential_scope) && a.protocol == b.protocol &&
        a.endpoint == b.endpoint && a.model == b.model;
}

// Load the system ICU character iterator only when the user is reviewing
// non-ASCII text. A missing iterator leaves the Unicode scalar count intact.
// https://learn.microsoft.com/windows/win32/intl/international-components-for-unicode--icu-
size_t visible_characters(std::wstring_view text, size_t fallback) {
    if (text.empty() || std::ranges::all_of(text, [](wchar_t c) { return c < 128; })) return fallback;
    struct Library {
        HMODULE handle{LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
        ~Library() { if (handle) FreeLibrary(handle); }
    } library;
    if (!library.handle) return fallback;
    using Open = void* (__cdecl*)(int32_t, const char*, const wchar_t*, int32_t, int32_t*);
    using Next = int32_t (__cdecl*)(void*);
    using Close = void (__cdecl*)(void*);
    const auto open = std::bit_cast<Open>(GetProcAddress(library.handle, "ubrk_open"));
    const auto next = std::bit_cast<Next>(GetProcAddress(library.handle, "ubrk_next"));
    const auto close = std::bit_cast<Close>(GetProcAddress(library.handle, "ubrk_close"));
    if (!open || !next || !close) return fallback;
    constexpr int32_t character_break = 0;
    int32_t error = 0;
    auto* iterator = open(character_break, "", text.data(), static_cast<int32_t>(text.size()), &error);
    if (!iterator) return fallback;
    size_t count = 0;
    if (error <= 0) while (next(iterator) != -1) ++count;
    close(iterator);
    return count ? count : fallback;
}

std::wstring recognition_duration(ULONGLONG started_tick) {
    const auto elapsed = started_tick ? GetTickCount64() - started_tick : 0;
    if (!elapsed) return {};
    wchar_t time[32]{};
    if (elapsed >= 1000) swprintf_s(time, L" · %.1f s", static_cast<double>(elapsed) / 1000.0);
    else swprintf_s(time, L" · %llu ms", elapsed);
    return time;
}
} // namespace

void OcrWindow::show_source_counts(std::wstring_view draft) {
    if (!source_counts_ || !reviewing_) return;
    KillTimer(window_, counts_timer);
    const auto counts = ocr_source_counts(draft);
    const auto characters = visible_characters(draft, counts.characters);
    std::wstring caption = std::to_wstring(counts.lines);
    caption += prefs_.label(L" 行 · ", counts.lines == 1 ? L" line · " : L" lines · ");
    caption += std::to_wstring(characters);
    caption += prefs_.label(L" 字", characters == 1 ? L" char" : L" chars");
    SetWindowTextW(source_counts_, caption.c_str());
}

void OcrWindow::refresh_engines(std::optional<std::wstring_view> preferred_key) {
    if (!engine_) return;
    const auto* prior = selected_engine();
    const std::optional<RemoteOcrEngine> selected = prior && !preferred_key ? std::optional(*prior) : std::nullopt;
    SendMessageW(engine_, CB_RESETCONTENT, 0, 0);
    SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"Windows 离线", L"Windows offline")));
    engines_.clear();
    size_t index = 0;
    for (auto& option : ocr_engine_options(prefs_, mode_)) {
        if (SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option.name.c_str())) < 0) continue;
        if (preferred_key && *preferred_key == option.key) index = engines_.size() + 1;
        if (selected && selected->index() == option.engine.index()) {
            const bool match = std::visit([&](const auto& candidate) {
                const auto& previous = std::get<std::decay_t<decltype(candidate)>>(*selected);
                if constexpr (std::is_same_v<std::decay_t<decltype(candidate)>, TranslationProfile>) return same_model(candidate, previous);
                else return candidate == previous;
            }, option.engine);
            if (match) index = engines_.size() + 1;
        }
        engines_.push_back(std::move(option));
    }
    SendMessageW(engine_, CB_SETCURSEL, index, 0);
    update_engine_button();
}

const RemoteOcrEngine* OcrWindow::selected_engine() const {
    const auto index = SendMessageW(engine_, CB_GETCURSEL, 0, 0);
    if (index <= 0 || static_cast<size_t>(index) > engines_.size()) return nullptr;
    return &engines_[index - 1].engine;
}

void OcrWindow::engine_changed() {
    if (worker_.joinable()) return;
    update_engine_button();
    if (reviewing_) layout();
    if (selected_engine()) status(L"可将图片发送到所选服务识别。", L"Send this image to the selected service.");
    else status(L"已选择 Windows 离线引擎。", L"Windows offline OCR selected.");
}

void OcrWindow::update_engine_button() {
    const bool busy = worker_.joinable();
    EnableWindow(engine_, !busy);
    EnableWindow(recognize_, !busy || !worker_.get_stop_token().stop_requested());
    const auto title = busy ? prefs_.label(L"停止识别", L"Stop recognition") : selected_engine() ?
        prefs_.label(L"发送图片", L"Send image") : prefs_.label(L"重识", L"Recognize again");
    SetWindowTextW(recognize_, title);
    sync_text_flow_control();
    update_translation_controls();
}

void OcrWindow::recognize_again() {
    if (closing_ || !reviewing_) return;
    if (worker_.joinable()) {
        automatic_translation_ = AutomaticTranslation::None;
        worker_.request_stop();
        update_engine_button();
        KillTimer(window_, progress_timer);
        status(L"正在停止…", L"Stopping…");
        return;
    }
    const auto* selected = selected_engine();
    if (!selected) { start_recognition(); return; }
    if (const auto* service = std::get_if<FormulaService>(selected)) {
        if (formula_service_configured(*service)) start_recognition(*selected);
        else {
            refresh_engines();
            status(L"凭据已清除，请重新选择。", L"Credentials were cleared. Select an engine again.");
        }
        return;
    }
    if (const auto* service = std::get_if<OcrServiceSelection>(selected)) {
        if (configured_ocr_service(service->service) == *service) start_recognition(*selected);
        else {
            refresh_engines();
            status(L"云识字配置已更改，请重新选择。", L"Cloud OCR settings changed. Select an engine again.");
        }
        return;
    }
    const auto& model = std::get<TranslationProfile>(*selected);
    const auto& entries = prefs_.translation_profiles.entries;
    const auto current = std::ranges::find_if(entries, [&](const auto& entry) {
        return entry.connection.enabled && same_model(entry.connection, model);
    });
    if (current == entries.end()) {
        refresh_engines();
        status(L"模型配置已更改，请重新选择。", L"Model settings changed. Select an engine again.");
        return;
    }
    start_recognition(*selected);
}

void OcrWindow::start_next_recognition() {
    if (auto translation = std::exchange(translation_seed_, std::nullopt)) {
        using_remote_ = false;
        update_engine_button();
        SendMessageW(text_, EM_SETREADONLY, FALSE, 0);
        std::vector<size_t> offsets;
        result_ = std::move(translation->source);
        auto original = join_ocr_lines(result_.lines, displayed_flow(result_.table.has_value()), &offsets);
        set_text_result(std::move(original), std::move(offsets));
        seed_translation(std::move(*translation));
    } else if (auto seed = std::exchange(seed_, std::nullopt)) {
        using_remote_ = false;
        if (seed->remote && !prefs_.default_ocr_engine.empty()) refresh_engines(prefs_.default_ocr_engine);
        update_engine_button();
        finish_result(std::move(*seed));
    } else {
        const auto automatic = automatic_translation_;
        std::optional<RemoteOcrEngine> remote;
        const auto& preferred = mode_ == OcrMode::Formula ? prefs_.default_formula_engine : prefs_.default_ocr_engine;
        if (!screenshot_translation_entry_ && !preferred.empty()) {
            refresh_engines(preferred);
            if (const auto* selected = selected_engine()) remote = *selected;
        }
        start_recognition(std::move(remote), true);
        automatic_translation_ = automatic;
    }
}

void OcrWindow::start_recognition(std::optional<RemoteOcrEngine> remote, bool fallback_offline) {
    const auto language = prefs_.ocr_language;
    const bool formula = mode_ == OcrMode::Formula;
    const bool scan_codes = !formula && !codes_scanned_;
    pending_ = {};
    using_remote_ = remote.has_value();
    started_ = GetTickCount64();
    SendMessageW(text_, EM_SETREADONLY, TRUE, 0);
    stop_speech();
    invalidate_translation();
    if (using_remote_) status(L"正在发送图片并识别…", L"Sending image for recognition…");
    else if (formula) status(L"正在离线识别公式…", L"Recognizing formula offline…");
    else status(L"正在离线识字…", L"Recognizing text offline…");
    worker_ = std::jthread([this, hwnd = window_, image = source_, language, formula, scan_codes,
                            remote = std::move(remote), fallback_offline](std::stop_token stop) {
        if (remote) {
            try { pending_.remote = recognize_with_remote_engine(*remote, *image, mode_, stop); }
            catch (...) { pending_.remote.emplace(); }
            const auto& request = pending_.remote->request;
            if (request.status == TranslateStatus::HttpError)
                log_diagnostic_event(DiagnosticEvent::RemoteOcrHttpError, request.http_status);
            else if (request.status != TranslateStatus::Complete && request.status != TranslateStatus::Canceled)
                log_diagnostic_event(DiagnosticEvent::RemoteOcrFailed, static_cast<uint32_t>(request.status));
            if (fallback_offline && pending_.remote->request.status != TranslateStatus::Complete && !stop.stop_requested()) {
                pending_.remote.reset();
                pending_.used_offline_fallback = true;
            }
        }
        if (!pending_.remote && !stop.stop_requested()) {
            const auto tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
            try { pending_.offline = formula ? recognize_formula(*image, stop, tag) : recognize_text(*image, stop, tag); }
            catch (...) { pending_.offline = {}; }
            const auto state = pending_.offline.status;
            if (state != OcrStatus::Complete && state != OcrStatus::Canceled)
                log_diagnostic_event(DiagnosticEvent::OfflineOcrFailed, static_cast<uint32_t>(state));
        }
        if (scan_codes && !stop.stop_requested()) {
            try { pending_.codes = read_barcodes(*image, image->bounds(), stop); } catch (...) { pending_.codes.clear(); }
            pending_.scanned_codes = !stop.stop_requested();
        }
        PostMessageW(hwnd, recognition_ready, 0, 0);
    });
    SetTimer(window_, progress_timer, 1000, nullptr);
    update_engine_button();
}

void OcrWindow::show_progress() {
    if (!worker_.joinable() || worker_.get_stop_token().stop_requested() || review_when_ready_) return;
    const auto seconds = (GetTickCount64() - started_) / 1000;
    if (seconds < 2) return;
    wchar_t label[96]{};
    const auto format = using_remote_ ? prefs_.label(L"正在识别… %llu 秒", L"Recognizing… %llu s") :
        mode_ == OcrMode::Formula ? prefs_.label(L"正在离线识别公式… %llu 秒", L"Recognizing formula offline… %llu s") :
                                   prefs_.label(L"正在离线识字… %llu 秒", L"Recognizing text offline… %llu s");
    swprintf_s(label, format, seconds);
    SetWindowTextW(status_, label);
}

void OcrWindow::ready() {
    if (!worker_.joinable()) return;
    KillTimer(window_, progress_timer);
    const bool canceled = worker_.get_stop_token().stop_requested();
    worker_.join();
    auto completed = std::exchange(pending_, {});
    if (closing_) { notify_closed(); return; }
    if (std::exchange(restart_pending_, false)) { start_next_recognition(); return; }
    update_engine_button();
    if (reviewing_) SendMessageW(text_, EM_SETREADONLY, FALSE, 0);
    if (canceled) {
        automatic_translation_ = AutomaticTranslation::None;
        status(L"已停止识别", L"Recognition stopped");
        return;
    }
    if (std::exchange(review_when_ready_, false)) {
        seed_ = std::move(completed);
        if (&request_review() != this) return;
        completed = std::move(*seed_);
        seed_.reset();
    }
    finish_result(std::move(completed));
}

void OcrWindow::finish_result(RecognitionResult completed) {
    const bool translate = std::exchange(automatic_translation_, AutomaticTranslation::None) == AutomaticTranslation::AfterRecognition;
    if (completed.scanned_codes) {
        codes_scanned_ = true;
        codes_ = std::move(completed.codes);
        codes_ready_ = !codes_.empty();
        if (codes_ready_) {
            const auto title = std::wstring(prefs_.label(L"码结果", L"Codes")) + L" (" + std::to_wstring(codes_.size()) + L")…";
            SetWindowTextW(codes_button_, title.c_str());
            ShowWindow(codes_button_, SW_SHOWNA);
            layout();
        }
    }
    if (completed.remote) finish_remote(std::move(*completed.remote));
    else {
        if (completed.used_offline_fallback) {
            SendMessageW(engine_, CB_SETCURSEL, 0, 0);
            update_engine_button();
        }
        finish_offline(std::move(completed.offline), completed.used_offline_fallback);
    }
    if (translate && !recognized_.empty() && translation_visible_ && !closing_) {
        automatic_translation_ = AutomaticTranslation::ReadyDefault;
        start_automatic_translation();
    }
}

OcrTextFlow OcrWindow::displayed_flow(bool table) const {
    return reviewing_ && mode_ == OcrMode::Text && !table ? text_flow_ : OcrTextFlow::Lines;
}

void OcrWindow::sync_text_flow_control() {
    if (!merge_paragraphs_) return;
    const auto check = displayed_flow(table_ready_) == OcrTextFlow::Paragraphs ? BST_CHECKED : BST_UNCHECKED;
    SendMessageW(merge_paragraphs_, BM_SETCHECK, check, 0);
    EnableWindow(merge_paragraphs_, reviewing_ && !worker_.joinable() && draft_matches_recognition_ && !table_ready_);
}

bool OcrWindow::reflow_text_result() {
    const auto flow = displayed_flow(result_.table.has_value());
    std::vector<size_t> offsets;
    auto text = remote_transcript_.empty() ? join_ocr_lines(result_.lines, flow, &offsets)
        : flow == OcrTextFlow::Paragraphs ? merge_ocr_transcript(remote_transcript_) : remote_transcript_;
    if (text == recognized_) return false;
    set_text_result(std::move(text), std::move(offsets));
    return true;
}

void OcrWindow::toggle_text_flow() {
    if (closing_ || !IsWindowEnabled(merge_paragraphs_)) return;
    text_flow_ = text_flow_ == OcrTextFlow::Lines ? OcrTextFlow::Paragraphs : OcrTextFlow::Lines;
    preferred_flow_ = text_flow_;
    sync_text_flow_control();
    if (!reflow_text_result()) return;

    const auto queued = automatic_translation_;
    const bool translating = accept_translation_updates_ && !translation_worker_.get_stop_token().stop_requested();
    const bool translated = std::ranges::any_of(translation_responses_, &TranslationResponse::ready);
    stop_speech();
    invalidate_translation();
    if (!translation_visible_) return;
    if (queued == AutomaticTranslation::ReadyDefault || queued == AutomaticTranslation::ReadySelected)
        automatic_translation_ = queued;
    else if (translating || translated) automatic_translation_ = AutomaticTranslation::ReadySelected;
    if (automatic_translation_ != AutomaticTranslation::None && translation_worker_.joinable())
        status(L"正在切换原文排版…", L"Updating source layout…");
    start_automatic_translation();
}

void OcrWindow::set_text_result(std::wstring text, std::vector<size_t> line_offsets) {
    recognized_ = std::move(text);
    active_line_.reset();
    line_offsets_ = std::move(line_offsets);
    setting_recognized_text_ = true;
    SetWindowTextW(text_, recognized_.c_str());
    setting_recognized_text_ = false;
    show_source_counts(recognized_);
    SendMessageW(text_, EM_EMPTYUNDOBUFFER, 0, 0);
    draft_matches_recognition_ = !recognized_.empty() && static_cast<size_t>(GetWindowTextLengthW(text_)) == recognized_.size();
    EnableWindow(copy_, !recognized_.empty());
    table_ready_ = result_.table.has_value();
    ShowWindow(copy_table_, reviewing_ && table_ready_ ? SW_SHOWNA : SW_HIDE);
    sync_text_flow_control();
    update_translation_controls();
    if (reviewing_) layout();
}

void OcrWindow::finish_offline(OcrResult result, bool used_offline_fallback) {
    const auto flow = displayed_flow(result.table.has_value());
    std::vector<size_t> offsets;
    auto text = result.status == OcrStatus::Complete ? join_ocr_lines(result.lines, flow, &offsets) : std::wstring{};
    if (mode_ == OcrMode::Formula) {
        const auto latex = formula_latex(text);
        if (!latex.empty()) {
            SetWindowTextW(text_, latex.c_str());
            update_formula_preview();
            if (used_offline_fallback) status(L"云公式识别失败 · 已用离线引擎", L"Cloud formula recognition failed · used offline OCR");
            else status(L"离线基础识别 · 请对照原图核对", L"Basic offline recognition · check against the source");
        } else if (result.status == OcrStatus::Unavailable)
            status(L"安装 Windows 离线识字语言包后可识别公式", L"Install a Windows OCR language pack to recognize formulas");
        else status(L"离线引擎未识别出公式", L"Offline OCR found no formula");
        return;
    }
    if (text.empty()) {
        if (codes_ready_ && recognized_.empty()) {
            if (&request_review() != this) return;
            preview_center_ = handle_point(codes_.front().bounds, Handle::None);
            layout_preview();
            SetFocus(codes_button_);
            status(L"已找到二维码或条码", L"QR codes or barcodes found");
        } else if (result.status == OcrStatus::Unavailable) {
            status(L"识字语言不可用。请在 Windows 安装对应的 OCR 语言包。",
                  L"OCR language unavailable. Install its Windows OCR language pack.");
        } else if (result.status == OcrStatus::InputTooLarge) {
            status(L"图片太长，请分段框选后再试。", L"Image is too long. Select a smaller region and try again.");
        } else if (result.status == OcrStatus::Complete) status(L"没有识别到文字。", L"No text found.");
        else status(L"识字未完成，请重试。", L"Couldn't finish recognition. Try again.");
        return;
    }
    remote_transcript_.clear();
    result_ = std::move(result);
    set_text_result(std::move(text), std::move(offsets));
    if (reviewing_) {
        const auto duration = recognition_duration(started_);
        if (table_ready_) {
            const auto msg = std::wstring(prefs_.label(L"已识别表格 · Alt 复制 TSV", L"Table · Alt for TSV")) + duration;
            status(msg.c_str(), msg.c_str());
        } else if (used_offline_fallback) {
            const auto msg = std::wstring(prefs_.label(L"已回退离线", L"Offline fallback")) + duration;
            status(msg.c_str(), msg.c_str());
        } else {
            const auto msg = std::wstring(prefs_.label(L"离线识字完成", L"Offline OCR")) + duration;
            status(msg.c_str(), msg.c_str());
        }
    } else if (copy_result(false, used_offline_fallback) && review_result_ &&
               ocr_result_needs_review(result_.lines, table_ready_, prefs_.ocr_auto_review)) request_review();
}

void OcrWindow::finish_remote(VisionResult result) {
    switch (result.request.status) {
    case TranslateStatus::Complete:
        if (mode_ == OcrMode::Formula) {
            SetWindowTextW(text_, result.text.c_str());
            update_formula_preview();
        } else {
            result_ = {};
            remote_transcript_ = std::move(result.text);
            auto text = displayed_flow(false) == OcrTextFlow::Paragraphs ? merge_ocr_transcript(remote_transcript_)
                                                                         : remote_transcript_;
            set_text_result(std::move(text));
        }
        if (reviewing_) {
            const auto duration = recognition_duration(started_);
            const auto msg = std::wstring(prefs_.label(L"识别完成", L"Recognized")) + duration;
            status(msg.c_str(), msg.c_str());
        } else if (copy_result(false) && review_result_ && ocr_transcript_needs_review(remote_transcript_, prefs_.ocr_auto_review)) request_review();
        return;
    case TranslateStatus::HttpError: {
        wchar_t message[96]{};
        swprintf_s(message, prefs_.label(L"识别请求失败 (HTTP %u)", L"Recognition request failed (HTTP %u)"), result.request.http_status);
        status(message, message);
        return;
    }
    case TranslateStatus::Canceled: status(L"已停止识别", L"Recognition stopped"); return;
    case TranslateStatus::Disabled:
    case TranslateStatus::InvalidProfile:
    case TranslateStatus::OfflineUnavailable:
    case TranslateStatus::UnsupportedLanguage: status(L"请在设置中核对服务配置。", L"Check the service configuration in Settings."); return;
    case TranslateStatus::Limit: status(L"图片或结果超出上限。可缩小选区重试。", L"Image or result exceeds the limit. Try a smaller selection."); return;
    case TranslateStatus::InvalidResponse: status(L"服务没有返回有效的识别结果。", L"The service returned no valid recognition result."); return;
    case TranslateStatus::Network: status(L"无法完成识别请求。可重试。", L"Couldn't complete the recognition request. Try again."); return;
    }
}

} // namespace wsnip::win
