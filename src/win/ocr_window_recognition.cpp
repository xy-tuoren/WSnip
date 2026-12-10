#include "win/ocr_window.hpp"

#include "core/formula.hpp"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace wsnip::win {
namespace {
bool same_model(const TranslationProfile& a, const TranslationProfile& b) {
    return IsEqualGUID(a.credential_scope, b.credential_scope) && a.protocol == b.protocol &&
        a.endpoint == b.endpoint && a.model == b.model;
}
} // namespace

void OcrWindow::refresh_engines() {
    std::optional<RemoteEngine> selected;
    if (const auto* prior = selected_engine()) selected = *prior;
    SendMessageW(engine_, CB_RESETCONTENT, 0, 0);
    SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"Windows 离线", L"Windows offline")));
    engines_.clear();
    size_t index = 0;
    const auto add = [&](const wchar_t* name, RemoteEngine engine) {
        if (SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name)) < 0) return;
        if (selected && selected->index() == engine.index()) {
            const bool match = std::visit([&](const auto& option) {
                const auto& prior = std::get<std::decay_t<decltype(option)>>(*selected);
                if constexpr (std::is_same_v<std::decay_t<decltype(option)>, TranslationProfile>) return same_model(option, prior);
                else return option == prior;
            }, engine);
            if (match) index = engines_.size() + 1;
        }
        engines_.push_back(std::move(engine));
    };
    for (const auto& entry : prefs_.translation_profiles.entries) {
        if (!entry.connection.enabled || !translation_uses_model(entry.connection.protocol) || !valid_translation_profile(entry.connection)) continue;
        const auto name = std::wstring(prefs_.label(L"模型 · ", L"Model · ")) + entry.display_name(prefs_.chinese());
        add(name.c_str(), entry.connection);
    }
    if (mode_ == OcrMode::Formula) {
        for (const auto service : {FormulaService::SimpleTex, FormulaService::Mathpix}) {
            if (formula_service_configured(service)) add(formula_service_name(service), service);
        }
    } else {
        for (const auto service : {OcrService::Baidu, OcrService::Tencent, OcrService::Youdao, OcrService::Custom}) {
            if (const auto configured = configured_ocr_service(service)) add(ocr_service_name(service, prefs_.chinese()), *configured);
        }
    }
    SendMessageW(engine_, CB_SETCURSEL, index, 0);
    update_engine_button();
}

const OcrWindow::RemoteEngine* OcrWindow::selected_engine() const {
    const auto index = SendMessageW(engine_, CB_GETCURSEL, 0, 0);
    if (index <= 0 || static_cast<size_t>(index) > engines_.size()) return nullptr;
    return &engines_[index - 1];
}

void OcrWindow::engine_changed() {
    if (worker_.joinable()) return;
    update_engine_button();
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
        update_engine_button();
        finish_result(std::move(*seed));
    } else {
        const auto automatic = automatic_translation_;
        start_recognition();
        automatic_translation_ = automatic;
    }
}

void OcrWindow::start_recognition(std::optional<RemoteEngine> remote) {
    const auto language = prefs_.ocr_language;
    const bool formula = mode_ == OcrMode::Formula;
    const bool scan_codes = !remote && !formula && !codes_scanned_;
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
                            remote = std::move(remote)](std::stop_token stop) {
        if (remote) {
            try {
                if (const auto* model = std::get_if<TranslationProfile>(&*remote))
                    pending_.remote = recognize_with_model(*model, *image, mode_, stop);
                else if (const auto* service = std::get_if<FormulaService>(&*remote))
                    pending_.remote = recognize_with_formula_service(*service, *image, stop);
                else pending_.remote = recognize_with_ocr_service(std::get<OcrServiceSelection>(*remote), *image, stop);
            } catch (...) { pending_.remote = {}; }
        } else {
            const auto tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
            try { pending_.offline = formula ? recognize_formula(*image, stop, tag) : recognize_text(*image, stop, tag); }
            catch (...) { pending_.offline = {}; }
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
    if (!worker_.joinable() || worker_.get_stop_token().stop_requested()) return;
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
    if (using_remote_) finish_remote(std::move(completed.remote));
    else finish_offline(std::move(completed.offline));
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
    SendMessageW(text_, EM_EMPTYUNDOBUFFER, 0, 0);
    draft_matches_recognition_ = !recognized_.empty() && static_cast<size_t>(GetWindowTextLengthW(text_)) == recognized_.size();
    EnableWindow(copy_, !recognized_.empty());
    table_ready_ = result_.table.has_value();
    ShowWindow(copy_table_, reviewing_ && table_ready_ ? SW_SHOWNA : SW_HIDE);
    sync_text_flow_control();
    update_translation_controls();
    if (reviewing_) layout();
}

void OcrWindow::finish_offline(OcrResult result) {
    const auto flow = displayed_flow(result.table.has_value());
    std::vector<size_t> offsets;
    auto text = result.status == OcrStatus::Complete ? join_ocr_lines(result.lines, flow, &offsets) : std::wstring{};
    if (mode_ == OcrMode::Formula) {
        const auto latex = formula_latex(text);
        if (!latex.empty()) {
            SetWindowTextW(text_, latex.c_str());
            update_formula_preview();
            status(L"离线基础识别 · 请对照原图核对", L"Basic offline recognition · check against the source");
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
        if (table_ready_) status(L"已识别表格 · 按住 Alt 复制 TSV", L"Table recognized · hold Alt to copy TSV");
        else status(L"离线识字已完成", L"Offline recognition complete");
    } else {
        copy_result(false);
        if (review_result_ && ocr_result_needs_review(result_.lines, table_ready_, prefs_.ocr_auto_review)) request_review();
    }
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
        status(L"识别已完成 · 请对照原图核对", L"Recognition complete · check against the source");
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
