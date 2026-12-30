#include "win/overlay.hpp"
#include "core/backdrop_beautifier.hpp"
#include "core/window_shadow.hpp"

namespace wsnip::win {

void Overlay::start_isolated_window(Point probe, bool pin) {
    if (ended_ || embedded_ || editing_pin_ || start_action_ || tools_.redacting ||
        drag_ != Drag::None || window_worker_.joinable()) return;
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
    const auto active_backdrop = backdrop_;
    const auto active_aspect = backdrop_aspect_;
    const int active_radius = effective_radius();
    try {
        window_worker_ = std::jthread([this, target, scale, active_backdrop, active_aspect, active_radius, notify = hwnd_](std::stop_token stop) {
            try {
                window_capture_ = capture_isolated_window(target, stop);
                if (window_capture_ && !stop.stop_requested()) {
                    auto& [image, bounds] = *window_capture_;
                    if (active_backdrop != BackdropStyle::None) {
                        auto beautified = apply_backdrop_beautifier(image, active_backdrop, scale, active_radius, active_aspect, stop);
                        if (!beautified.image.empty()) {
                            const auto x = bounds.left - beautified.card_rect.left;
                            const auto y = bounds.top - beautified.card_rect.top;
                            bounds = beautified.image.bounds().offset(x, y);
                            image = std::move(beautified.image);
                        }
                    } else {
                        auto shadowed = add_window_shadow(image, scale, stop);
                        if (!shadowed.image.empty()) {
                            const auto x = bounds.left - shadowed.content_origin.x;
                            const auto y = bounds.top - shadowed.content_origin.y;
                            bounds = shadowed.image.bounds().offset(x, y);
                            image = std::move(shadowed.image);
                        }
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

void Overlay::cycle_backdrop(bool reverse) {
    constexpr int count = static_cast<int>(BackdropStyle::Count);
    const int cur = static_cast<int>(backdrop_);
    backdrop_ = static_cast<BackdropStyle>((cur + (reverse ? count - 1 : 1)) % count);
    tools_.backdrop = backdrop_;
    announce_description();
    invalidate(unite(selection_.inflated(dip(12, dpi())), ui_bounds()));
}

void Overlay::show_save_menu() {
    const auto button = layout_.frame(Item::SaveMenu);
    if (!regular_capture() || ended_ || selection_.empty() || button.empty() ||
        drag_ != Drag::None || !tools_.enabled(Item::SaveMenu)) return;
    const auto folders = save_folder_options(prefs_.folder, prefs_.recent_save_folders, prefs_.chinese());
    const std::unique_ptr<std::remove_pointer_t<HMENU>, decltype(&DestroyMenu)> menu(CreatePopupMenu(), DestroyMenu);
    if (!menu) return;
    constexpr UINT save_as = 100;
    for (size_t i = 0; i < folders.size(); ++i) {
        auto label = folders[i].label;
        // The system high-contrast menu processes accelerator prefixes.
        if (palette_.contrast) {
            for (size_t pos = 0; (pos = label.find(L'&', pos)) != std::wstring::npos; pos += 2)
                label.insert(pos, 1, L'&');
        }
        AppendMenuW(menu.get(), MF_STRING, i + 1, label.c_str());
    }
    if (!folders.empty()) AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, save_as, prefs_.label(L"另存为…\tCtrl+Shift+S", L"Save as…\tCtrl+Shift+S"));
    const auto glyph = [&folders, accent = palette_.blue](Painter& pen, ID2D1StrokeStyle*, UINT command,
                                                          bool, Point center, float scale, D2D1_COLOR_F ink) {
        if (command != save_as && (!command || command > folders.size())) return;
        const auto symbol = command == save_as ? SaveSymbol::SaveAs : folders[command - 1].symbol;
        if (symbol == SaveSymbol::Preferred || symbol == SaveSymbol::SaveAs) ink = accent;
        draw_save_glyph(pen, symbol, center, scale, ink);
    };
    // Keep the same gap on either side of the toolbars when Windows
    // flips the menu near the bottom of the current monitor.
    const auto bars = unite(layout_.main, layout_.style).offset(screen_.left, screen_.top).inflated(dip(6, dpi()));
    const RECT exclude{bars.left, bars.top, bars.right, bars.bottom};
    const Point anchor{screen_.left + layout_.main.right - dip(54, dpi()), bars.bottom};
    const UINT choice = track_themed_popup_menu(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_RIGHTALIGN | TPM_VERTICAL,
                                                 anchor.x, anchor.y, hwnd_, prefs_.appearance, prefs_.surface_style,
                                                 {glyph, prefs_.chinese(), exclude});
    if (ended_ || !tools_.enabled(Item::SaveMenu)) return;
    if (choice == save_as) finish(Output::SaveAs);
    else if (choice && choice <= folders.size()) finish(Output::Save, {}, folders[choice - 1].path);
}

void Overlay::show_backdrop_menu(Point anchor) {
    if (!regular_capture() || ended_) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    constexpr UINT style_base = 100;
    constexpr UINT aspect_base = 200;
    for (int i = 0; i < static_cast<int>(BackdropStyle::Count); ++i) {
        const auto style = static_cast<BackdropStyle>(i);
        UINT flags = MF_STRING | (backdrop_ == style ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(menu, flags, style_base + static_cast<UINT>(i), backdrop_style_label(style, prefs_.chinese()));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (int i = 0; i < static_cast<int>(BackdropAspectRatio::Count); ++i) {
        const auto ratio = static_cast<BackdropAspectRatio>(i);
        UINT flags = MF_STRING | (backdrop_aspect_ == ratio ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(menu, flags, aspect_base + static_cast<UINT>(i), backdrop_aspect_label(ratio, prefs_.chinese()));
    }
    POINT screen_pt{anchor.x, anchor.y};
    ClientToScreen(hwnd_, &screen_pt);
    const UINT cmd = track_themed_popup_menu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
                                             screen_pt.x, screen_pt.y, hwnd_, prefs_.appearance, prefs_.surface_style);
    DestroyMenu(menu);
    if (cmd >= style_base && cmd < style_base + static_cast<UINT>(BackdropStyle::Count)) {
        backdrop_ = static_cast<BackdropStyle>(cmd - style_base);
        tools_.backdrop = backdrop_;
        announce_description();
        invalidate(unite(selection_.inflated(dip(12, dpi())), ui_bounds()));
    } else if (cmd >= aspect_base && cmd < aspect_base + static_cast<UINT>(BackdropAspectRatio::Count)) {
        backdrop_aspect_ = static_cast<BackdropAspectRatio>(cmd - aspect_base);
        if (backdrop_ == BackdropStyle::None) {
            backdrop_ = BackdropStyle::OceanAurora;
            tools_.backdrop = backdrop_;
        }
        announce_description();
        invalidate(unite(selection_.inflated(dip(12, dpi())), ui_bounds()));
    }
}

std::wstring_view Overlay::status_caption() const {
    if (!window_status_.empty()) return window_status_;
    if (!translation_status_.empty()) return translation_status_;
    return redaction_status_;
}

} // namespace wsnip::win
