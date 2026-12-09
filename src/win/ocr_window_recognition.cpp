#include "win/ocr_window.hpp"

#include "core/formula.hpp"

#include <algorithm>
#include <utility>

namespace wsnip::win {
namespace {
bool same_model(const TranslationProfile& a, const TranslationProfile& b) {
    return IsEqualGUID(a.credential_scope, b.credential_scope) && a.protocol == b.protocol &&
        a.endpoint == b.endpoint && a.model == b.model;
}
} // namespace

void OcrWindow::refresh_engines() {
    const auto prior = SendMessageW(engine_, CB_GETCURSEL, 0, 0);
    std::optional<TranslationProfile> selected;
    if (prior > 0 && static_cast<size_t>(prior) <= engines_.size()) selected = engines_[prior - 1].connection;
    SendMessageW(engine_, CB_RESETCONTENT, 0, 0);
    SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"Windows 离线", L"Windows offline")));
    engines_.clear();
    size_t index = 0;
    for (const auto& entry : prefs_.translation_profiles.entries) {
        if (!entry.connection.enabled || !valid_translation_profile(entry.connection)) continue;
        const auto name = std::wstring(prefs_.label(L"模型 · ", L"Model · ")) + entry.display_name(prefs_.chinese());
        if (SendMessageW(engine_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str())) < 0) continue;
        engines_.push_back(entry);
        if (selected && same_model(*selected, entry.connection)) index = engines_.size();
    }
    SendMessageW(engine_, CB_SETCURSEL, index, 0);
    update_engine_button();
}

bool OcrWindow::model_selected() const {
    const auto index = SendMessageW(engine_, CB_GETCURSEL, 0, 0);
    return index > 0 && static_cast<size_t>(index) <= engines_.size();
}

void OcrWindow::engine_changed() {
    if (worker_.joinable()) return;
    update_engine_button();
    if (model_selected()) status(L"可将图片发送到所选模型识别。", L"Send this image to the selected model.");
    else status(L"已选择 Windows 离线引擎。", L"Windows offline OCR selected.");
}

void OcrWindow::update_engine_button() {
    const bool busy = worker_.joinable();
    EnableWindow(engine_, !busy);
    EnableWindow(recognize_, !busy || !worker_.get_stop_token().stop_requested());
    const auto title = busy ? prefs_.label(L"停止识别", L"Stop recognition") : model_selected() ?
        prefs_.label(L"发送图片", L"Send image") : prefs_.label(L"重识", L"Recognize again");
    SetWindowTextW(recognize_, title);
}

void OcrWindow::recognize_again() {
    if (closing_ || !reviewing_) return;
    if (worker_.joinable()) {
        worker_.request_stop();
        update_engine_button();
        KillTimer(window_, progress_timer);
        status(L"正在停止…", L"Stopping…");
        return;
    }
    if (!model_selected()) { start_recognition(); return; }
    const auto index = SendMessageW(engine_, CB_GETCURSEL, 0, 0);
    const auto& selected = engines_[index - 1].connection;
    const auto& entries = prefs_.translation_profiles.entries;
    const auto current = std::ranges::find_if(entries, [&](const auto& entry) {
        return entry.connection.enabled && same_model(entry.connection, selected);
    });
    if (current == entries.end()) {
        refresh_engines();
        status(L"模型配置已更改，请重新选择。", L"Model settings changed. Select an engine again.");
        return;
    }
    start_recognition(current->connection);
}

void OcrWindow::start_recognition(std::optional<TranslationProfile> profile) {
    const auto language = prefs_.ocr_language;
    const bool formula = mode_ == OcrMode::Formula;
    const bool scan_codes = !profile && !formula && !codes_scanned_;
    pending_ = {};
    using_model_ = profile.has_value();
    started_ = GetTickCount64();
    if (formula) SendMessageW(text_, EM_SETREADONLY, TRUE, 0);
    if (using_model_) status(L"正在发送图片并识别…", L"Sending image for recognition…");
    else if (formula) status(L"正在离线识别公式…", L"Recognizing formula offline…");
    else status(L"正在离线识字…", L"Recognizing text offline…");
    worker_ = std::jthread([this, hwnd = window_, language, formula, scan_codes, model = std::move(profile)](std::stop_token stop) {
        if (model) {
            try { pending_.model = recognize_with_model(*model, source_, mode_, stop); } catch (...) { pending_.model = {}; }
        } else {
            const auto tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
            try { pending_.offline = formula ? recognize_formula(source_, stop, tag) : recognize_text(source_, stop, tag); }
            catch (...) { pending_.offline = {}; }
        }
        if (scan_codes && !stop.stop_requested()) {
            try { pending_.codes = read_barcodes(source_, source_.bounds(), stop); } catch (...) { pending_.codes.clear(); }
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
    const auto format = using_model_ ? prefs_.label(L"正在用模型识别… %llu 秒", L"Recognizing with the model… %llu s") :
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
    if (closing_) { PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    update_engine_button();
    if (mode_ == OcrMode::Formula) SendMessageW(text_, EM_SETREADONLY, FALSE, 0);
    if (canceled) { status(L"已停止识别", L"Recognition stopped"); return; }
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
    if (using_model_) finish_model(std::move(completed.model));
    else finish_offline(std::move(completed.offline));
}

void OcrWindow::set_text_result(std::wstring text, OcrResult result) {
    recognized_ = std::move(text);
    result_ = std::move(result);
    active_line_.reset();
    line_offsets_.clear();
    line_offsets_.reserve(result_.lines.size());
    size_t offset = 0;
    for (const auto& line : result_.lines) {
        line_offsets_.push_back(offset);
        offset += line.text.size() + 2;
    }
    SetWindowTextW(text_, recognized_.c_str());
    EnableWindow(copy_, TRUE);
    table_ready_ = result_.table.has_value();
    ShowWindow(copy_table_, reviewing_ && table_ready_ ? SW_SHOWNA : SW_HIDE);
    if (reviewing_) layout();
}

void OcrWindow::finish_offline(OcrResult result) {
    auto text = result.status == OcrStatus::Complete ? join_ocr_lines(result.lines) : std::wstring{};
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
            preview_center_ = handle_point(codes_.front().bounds, Handle::None);
            show_review();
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
    set_text_result(std::move(text), std::move(result));
    if (reviewing_) {
        if (table_ready_) status(L"已识别表格 · 按住 Alt 复制 TSV", L"Table recognized · hold Alt to copy TSV");
        else status(L"离线识字已完成", L"Offline recognition complete");
    } else {
        copy_result(false);
        if (review_long_ && (result_.lines.size() > 15 || table_ready_)) show_review();
    }
}

void OcrWindow::finish_model(VisionResult result) {
    switch (result.request.status) {
    case TranslateStatus::Complete:
        if (mode_ == OcrMode::Formula) {
            SetWindowTextW(text_, result.text.c_str());
            update_formula_preview();
        } else set_text_result(std::move(result.text));
        status(L"模型识别已完成 · 请对照原图核对", L"Model recognition complete · check against the source");
        return;
    case TranslateStatus::HttpError: {
        wchar_t message[96]{};
        swprintf_s(message, prefs_.label(L"模型请求失败 (HTTP %u)", L"Model request failed (HTTP %u)"), result.request.http_status);
        status(message, message);
        return;
    }
    case TranslateStatus::Canceled: status(L"已停止识别", L"Recognition stopped"); return;
    case TranslateStatus::Disabled:
    case TranslateStatus::InvalidProfile: status(L"请在「模型与服务」核对设置。", L"Check the configuration in Models & services."); return;
    case TranslateStatus::Limit: status(L"图片或结果超出上限。可缩小选区重试。", L"Image or result exceeds the limit. Try a smaller selection."); return;
    case TranslateStatus::InvalidResponse: status(L"模型没有返回有效的识别结果。", L"The model returned no valid recognition result."); return;
    case TranslateStatus::Network: status(L"无法完成模型请求。可重试。", L"Couldn't complete the model request. Try again."); return;
    }
}

} // namespace wsnip::win
