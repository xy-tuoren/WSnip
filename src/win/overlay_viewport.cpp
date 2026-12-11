#include "win/overlay.hpp"
#include "core/collage.hpp"

#include <dwmapi.h>

namespace wsnip::win {

Overlay::Overlay(HWND host, Rect screen, AnnotationCanvas canvas, Preferences& preferences, Rect viewport, bool crop)
    : Overlay(host, preferences, std::move(canvas)) {
    screen_ = screen;
    viewport_frame_ = viewport;
    cropping_pin_ = crop;
    tools_.pin_on_enter = viewport.empty();
}

void Overlay::style_viewport_title() const {
    const BOOL dark = !high_contrast() && (prefs_.appearance == Appearance::Dark ||
        (prefs_.appearance == Appearance::System && system_dark()));
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
}

bool Overlay::prepare_viewport_bitmap(ID2D1RenderTarget& target) {
    const auto source = viewport_.source;
    if (source.empty()) return false;
    if (surface_.bitmap && uploaded_pixels_ == source) return true;
    surface_.bitmap = make_bitmap(target, *frozen_, source);
    if (!surface_.bitmap) {
        const int limit = static_cast<int>(target.GetMaximumBitmapSize());
        const auto displayed = window_rect(source);
        const auto fit = aspect_fit_rect({0, 0, std::min(limit, displayed.width()), std::min(limit, displayed.height())},
                                         {source.width(), source.height()});
        surface_.bitmap = make_bitmap(target, sample_collage_image(*frozen_, source, {fit.width(), fit.height()}));
    }
    uploaded_pixels_ = source;
    return surface_.bitmap != nullptr;
}

void Overlay::layout_viewport() {
    const auto scale = static_cast<int>(GetDpiForWindow(hwnd_));
    const int margin = dip(16, scale);
    const Rect stage{margin, margin, available_.right - dip(46, scale), available_.bottom - dip(103, scale)};
    const auto vertical = vertical_viewport();
    const Point size{frozen_->width(), frozen_->height()};
    auto layout = layout_annotation_viewport(stage, size, vertical, viewport_.position);
    if (viewport_.length > 0 && layout.length > 0 && layout.length != viewport_.length) {
        const auto position = MulDiv(viewport_.position, layout.length, viewport_.length);
        layout = layout_annotation_viewport(stage, size, vertical, position);
    }
    viewport_ = layout;
    image_frame_ = viewport_.frame;
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    info.nMax = std::max(0, viewport_.length - 1);
    info.nPage = static_cast<UINT>(viewport_.page);
    info.nPos = viewport_.position;
    SetScrollInfo(hwnd_, vertical ? SB_VERT : SB_HORZ, &info, TRUE);

    // Anchor the editing tools to the available canvas, so they stay put when the page scrolls.
    layout_ = layout_toolbar(stage, available_, scale, tools_.active, false, ToolbarUse::PinViewport,
                             tools_.undo || tools_.redo, toolbar_top_right_);
}

void Overlay::scroll_viewport(int position) {
    const bool extending_crop = cropping_pin_ && (drag_ == Drag::MakeSelection || drag_ == Drag::ResizeSelection);
    if (ended_ || viewport_worker_.joinable() || (drag_ != Drag::None && !extending_crop)) return;
    const auto next = std::clamp(position, 0, std::max(0, viewport_.length - viewport_.page));
    if (next == viewport_.position) return;
    end_text(true);
    viewport_.position = next;
    layout_viewport();
    if (extending_crop) move(client_cursor(hwnd_));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Overlay::viewport_scroll_command(unsigned command) {
    const auto current = viewport_.position;
    const auto line = dip(36, dpi());
    const auto page = std::max(line, viewport_.page - line);
    switch (command) {
    case SB_LINEUP: scroll_viewport(current - line); break;
    case SB_LINEDOWN: scroll_viewport(current + line); break;
    case SB_PAGEUP: scroll_viewport(current - page); break;
    case SB_PAGEDOWN: scroll_viewport(current + page); break;
    case SB_TOP: scroll_viewport(0); break;
    case SB_BOTTOM: scroll_viewport(viewport_.length); break;
    case SB_THUMBPOSITION: case SB_THUMBTRACK: {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_TRACKPOS;
        if (GetScrollInfo(hwnd_, vertical_viewport() ? SB_VERT : SB_HORZ, &info)) scroll_viewport(info.nTrackPos);
        break;
    }
    default: break;
    }
}

bool Overlay::viewport_key(UINT key) {
    switch (key) {
    case VK_PRIOR: viewport_scroll_command(SB_PAGEUP); return true;
    case VK_NEXT: viewport_scroll_command(SB_PAGEDOWN); return true;
    case VK_HOME: viewport_scroll_command(SB_TOP); return true;
    case VK_END: viewport_scroll_command(SB_BOTTOM); return true;
    case VK_UP: case VK_LEFT: case VK_DOWN: case VK_RIGHT:
        if (cropping_pin_) return false; // Arrow keys adjust the pixel selection.
        viewport_scroll_command(key == VK_UP || key == VK_LEFT ? SB_LINEUP : SB_LINEDOWN);
        return true;
    default: return false;
    }
}

void Overlay::finish_pin_output(Output action) {
    const auto region = selection_.offset(screen_.left, screen_.top);
    AnnotationCanvas canvas{frozen_, selection_, document_, radius_, active_watermark_};
    if (action == Output::Apply && !canvas.needs_render()) {
        // Undoing the last mark restores the original pixels, including their alpha and redo history.
        if (!cropping_pin_) {
            result_ = SelectionResult{action, {}, region};
            result_->pin_canvas = std::move(canvas);
        }
        dismiss();
        return;
    }
    auto render = [action, region, crop = cropping_pin_, canvas = std::move(canvas)](const Graphics& graphics, std::stop_token stop) mutable {
        auto image = render_export(graphics, *canvas.base, canvas.region, canvas.document,
                                   {canvas.radius, canvas.watermark}, stop);
        SelectionResult result{action, std::move(image), region};
        if (action == Output::Apply && !result.image.empty()) {
            if (crop) result.pin_crop = canvas.region;
            else result.pin_canvas = std::move(canvas);
        }
        return result;
    };
    if (!scrollable()) {
        result_ = render(graphics_, {});
        dismiss();
        return;
    }
    try {
        viewport_worker_ = std::jthread([this, window = hwnd_, render = std::move(render)](std::stop_token stop) mutable {
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
                try {
                    Graphics graphics;
                    if (graphics.open()) viewport_result_ = render(graphics, stop);
                } catch (...) {}
                CoUninitialize();
            }
            PostMessageW(window, viewport_render_done, 0, 0);
        });
        set_window_status(cropping_pin_ ? prefs_.label(L"正在裁剪图片 · Esc 取消", L"Cropping image · Esc to cancel")
                                        : prefs_.label(L"正在应用标注 · Esc 取消", L"Rendering annotations · Esc to cancel"));
    } catch (...) {
        set_window_status(prefs_.label(L"无法生成图片，请重试。", L"Couldn't render the image. Try again."));
    }
}

void Overlay::complete_viewport_render() {
    if (!viewport_worker_.joinable()) return;
    viewport_worker_.join();
    if (ended_) return;
    if (!viewport_result_ || viewport_result_->image.empty()) {
        set_window_status(prefs_.label(L"无法生成图片，请重试。", L"Couldn't render the image. Try again."));
        return;
    }
    result_ = std::move(viewport_result_);
    dismiss();
}

} // namespace wsnip::win
