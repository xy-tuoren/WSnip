#include "win/translate_window.hpp"

namespace wsnip::win {

void TranslateWindow::clear_edit_target() {
    if (!edit_target_) return;
    edit_target_.reset();
    if (GetFocus() == replace_) SetFocus(source_);
    ShowWindow(replace_, SW_HIDE);
    EnableWindow(replace_, FALSE);
    layout();
}

void TranslateWindow::start_replacement() {
    if (closing_ || job_ != Job::Idle || !edit_target_ || !translated_ready_ || GetForegroundWindow() != window_) return;
    auto result = responses_[shown_response_].text;
    if (!SetForegroundWindow(edit_target_->window)) {
        status(L"请复制结果后手动粘贴。", L"Copy the result and paste it in the source app.");
        return;
    }
    // Keep the translation available if verification in the source app fails.
    pin_.await_activation();
    stop_speech();
    job_ = Job::Replacement;
    set_busy(true);
    EnableWindow(copy_, FALSE);
    EnableWindow(read_result_, FALSE);
    status(L"正在检查原选区…", L"Checking the original selection…");
    worker_ = std::jthread([this, window = window_, target = std::move(*edit_target_), result = std::move(result)](std::stop_token stop) {
        try { replacement_status_ = replace_selection(target, window, result, stop); }
        catch (...) { replacement_status_ = ReplaceSelectionStatus::Failed; }
        PostMessageW(window, worker_done, 0, 0);
    });
}

void TranslateWindow::finish_replacement() {
    job_ = Job::Idle;
    clear_edit_target();
    if (replacement_status_ == ReplaceSelectionStatus::Complete) { close(); return; }
    pin_.watch_foreground();
    set_busy(false);
    refresh_result_status();
    switch (replacement_status_) {
    case ReplaceSelectionStatus::TargetChanged:
        status(L"原选区有变化，可复制结果后手动粘贴。", L"The original selection changed. Copy the result to paste it yourself.");
        break;
    case ReplaceSelectionStatus::PreserveUndo:
        status(L"已保留原输入框的撤销记录，可复制译文后粘贴。", L"Undo history preserved. Copy the translation to paste it in the source app.");
        break;
    case ReplaceSelectionStatus::InvalidText:
        status(L"结果超出输入框限制，可复制后手动粘贴。", L"The result exceeds the field's limits. Copy it to paste it yourself.");
        break;
    default:
        status(L"无法确认回填结果，请核对原输入框。", L"Couldn't confirm the replacement. Check the original field.");
        break;
    }
}

} // namespace wsnip::win
