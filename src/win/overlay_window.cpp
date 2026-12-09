#include "win/overlay.hpp"
#include "core/window_shadow.hpp"

namespace wsnip::win {

void Overlay::start_isolated_window(Point probe, bool pin) {
    if (ended_ || embedded_ || editing_pin_ || start_action_ || drag_ != Drag::None || window_worker_.joinable()) return;
    const auto* candidate = selected_window_ ? selected_window_ : candidate_at(probe);
    if (!candidate) {
        set_window_status(prefs_.label(L"请将指针移到要截取的窗口。", L"Point at the window to capture."));
        return;
    }

    end_text(true);
    reset_snap();
    cancel_redaction();
    window_fallback_ = candidate->bounds;
    window_pin_ = pin;
    const WindowCaptureTarget target{candidate->window, candidate->thread, candidate->process};
    const auto scale = monitor_dpi(global(handle_point(candidate->bounds, Handle::None)));
    try {
        window_worker_ = std::jthread([this, target, scale, notify = hwnd_](std::stop_token stop) {
            try {
                window_capture_ = capture_isolated_window(target, stop);
                if (window_capture_ && !stop.stop_requested()) {
                    auto& [image, bounds] = *window_capture_;
                    auto shadowed = add_window_shadow(image, scale, stop);
                    if (!shadowed.image.empty()) {
                        const auto x = bounds.left - shadowed.content_origin.x;
                        const auto y = bounds.top - shadowed.content_origin.y;
                        bounds = shadowed.image.bounds().offset(x, y);
                        image = std::move(shadowed.image);
                    }
                }
            } catch (...) {}
            PostMessageW(notify, isolated_window_done, 0, 0);
        });
    } catch (...) {
        complete_isolated_window();
        return;
    }
    set_window_status(prefs_.label(L"正在截取窗口 · Esc 取消", L"Capturing window · Esc to cancel"));
}

void Overlay::cancel_isolated_window() {
    if (window_worker_.request_stop()) set_window_status({});
}

void Overlay::complete_isolated_window() {
    const auto canceled = window_worker_.get_stop_token().stop_requested();
    if (window_worker_.joinable()) window_worker_.join();
    if (ended_ || canceled) {
        window_capture_.reset();
        return;
    }
    if (window_capture_) {
        result_ = SelectionResult{window_pin_ ? Output::Pin : Output::Copy,
                                  std::move(window_capture_->image), window_capture_->bounds};
        window_capture_.reset();
        dismiss();
        return;
    }
    if (selection_.empty()) update_selection(window_fallback_);
    set_window_status(prefs_.label(L"无法独立截取窗口 · 可继续使用普通选区",
                                   L"Window capture unavailable · You can still use the selection"));
}

void Overlay::set_window_status(std::wstring text) {
    KillTimer(hwnd_, window_status_timer);
    window_status_ = std::move(text);
    if (!window_status_.empty() && !window_worker_.joinable()) SetTimer(hwnd_, window_status_timer, 5000, nullptr);
    announce_description();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring_view Overlay::status_caption() const {
    if (!window_status_.empty()) return window_status_;
    if (!translation_status_.empty()) return translation_status_;
    return redaction_status_;
}

} // namespace wsnip::win
