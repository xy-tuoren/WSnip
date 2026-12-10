#include "win/overlay.hpp"
#include "core/collage.hpp"

#include <dwmapi.h>

namespace wsnip::win {

Overlay::Overlay(HWND host, Rect screen, std::shared_ptr<const Image> pinned, Preferences& preferences, Rect viewport)
    : host_(host), screen_(screen), frozen_(std::move(pinned)), viewport_frame_(viewport), prefs_(preferences),
      editing_pin_(true), palette_(Palette::load(preferences.appearance)) {}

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
    if (ended_ || viewport_worker_.joinable() || drag_ != Drag::None) return;
    const auto next = std::clamp(position, 0, std::max(0, viewport_.length - viewport_.page));
    if (next == viewport_.position) return;
    end_text(true);
    viewport_.position = next;
    layout_viewport();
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
    case VK_UP: case VK_LEFT: viewport_scroll_command(SB_LINEUP); return true;
    case VK_DOWN: case VK_RIGHT: viewport_scroll_command(SB_LINEDOWN); return true;
    default: return false;
    }
}

void Overlay::start_viewport_render(Output action, CaptureWatermark watermark) {
    if (action == Output::Apply && document_.marks().empty() && !radius_ && watermark.empty()) {
        dismiss();
        return;
    }
    try {
        viewport_worker_ = std::jthread([this, window = hwnd_, action, source = frozen_, region = selection_,
                                         document = document_, style = FinishStyle{radius_, std::move(watermark)}](std::stop_token stop) {
            Image output;
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
                try {
                    Graphics graphics;
                    if (graphics.open()) output = render_export(graphics, *source, region, document, style, stop);
                } catch (...) {}
                CoUninitialize();
            }
            viewport_result_ = SelectionResult{action, std::move(output), region.offset(screen_.left, screen_.top)};
            PostMessageW(window, viewport_render_done, 0, 0);
        });
        set_window_status(prefs_.label(L"正在应用标注 · Esc 取消", L"Rendering annotations · Esc to cancel"));
    } catch (...) {
        set_window_status(prefs_.label(L"无法生成标注图片，请重试。", L"Couldn't render the annotated image. Try again."));
    }
}

void Overlay::complete_viewport_render() {
    if (!viewport_worker_.joinable()) return;
    viewport_worker_.join();
    if (ended_) return;
    if (!viewport_result_ || viewport_result_->image.empty()) {
        set_window_status(prefs_.label(L"无法生成标注图片，请重试。", L"Couldn't render the annotated image. Try again."));
        return;
    }
    result_ = std::move(viewport_result_);
    dismiss();
}

} // namespace wsnip::win
