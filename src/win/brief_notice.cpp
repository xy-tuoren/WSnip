#include "win/brief_notice.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wsnip::win {
namespace {
constexpr auto notice_class = L"WSnip.BriefNotice";
constexpr UINT_PTR dismiss_notice = 1;
} // namespace

void BriefNotice::present(const wchar_t* text, Point anchor, Appearance appearance, int tenths, SurfaceStyle surface) {
    close();
    if (!text || !*text || tenths <= 0) return;
    const auto area = work_area(anchor);
    if (area.empty()) return;
    const auto dpi = monitor_dpi(anchor);
    const auto u = [dpi](int value) { return dip(value, dpi); };
    const float scale = dpi / 96.0f;

    Graphics graphics;
    if (!graphics.open()) return;

    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = notice_class;
    type.lpfnWndProc = dispatch;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    const auto theme = UiTheme::load(appearance, surface);
    const float font_size = 13.5f * scale;
    int text_width = u(120);
    if (const auto layout = graphics.layout(text, font_size, true, static_cast<float>(area.width()), static_cast<float>(u(36)))) {
        DWRITE_TEXT_METRICS metrics{};
        if (SUCCEEDED(layout->GetMetrics(&metrics)))
            text_width = static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace));
    }

    const int pad = u(10); // Room for crisp anti-aliased soft drop shadow.
    const int badge_sz = u(18);
    const int badge_gap = u(8);
    const int inner_pad_x = u(16);
    const int content_w = badge_sz + badge_gap + text_width;
    const int card_w = std::min(area.width() - pad * 2, std::max(u(120), content_w + inner_pad_x * 2));
    const int card_h = std::min(area.height() - pad * 2, u(40));
    if (card_w <= u(24) || card_h <= u(16)) return;
    const int total_w = card_w + pad * 2;
    const int total_h = card_h + pad * 2;
    const int left = area.left + (area.width() - total_w) / 2;
    const int top = std::max(area.top, area.bottom - total_h - u(18));

    BgraDib dib;
    if (!dib.resize({total_w, total_h})) return;
    std::memset(dib.pixels(), 0, static_cast<size_t>(total_w) * static_cast<size_t>(total_h) * sizeof(uint32_t));

    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1DCRenderTarget> target;
    if (FAILED(graphics.d2d->CreateDCRenderTarget(&props, &target))) return;
    RECT full{0, 0, total_w, total_h};
    if (FAILED(target->BindDC(dib.dc(), &full))) return;

    target->BeginDraw();
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    Painter pen(*target.Get(), graphics);
    const Rect card{pad, pad, pad + card_w, pad + card_h};
    // Unified centered standard Toast card style matching MSnip ToastHUD (12 DIP corners,
    // optically centered accent check badge + title).
    paint_porcelain_panel(pen, card, 12.0f * scale, theme, scale, true);

    const int max_text_w = std::max(u(24), card_w - inner_pad_x * 2 - badge_sz - badge_gap);
    const int draw_text_w = std::min(text_width, max_text_w);
    const int group_w = badge_sz + badge_gap + draw_text_w;
    const int group_left = card.left + std::max(inner_pad_x, (card_w - group_w) / 2);
    const int cy = card.top + card_h / 2;

    const Point badge_center{group_left + badge_sz / 2, cy};
    const float badge_r = badge_sz * 0.5f;
    const D2D1_COLOR_F badge_bg = theme.contrast ? theme.accent : theme.active_soft_fill;
    const D2D1_COLOR_F badge_fg = theme.contrast ? theme.on_accent : theme.accent;
    pen.circle(badge_center, badge_r, badge_bg);
    if (!theme.contrast) {
        pen.ring(badge_center, badge_r - 0.5f * scale, theme.border_hairline, std::max(1.0f, 1.0f * scale));
    }
    const float inset = 4.2f * scale;
    const D2D1_RECT_F check_r = D2D1::RectF(
        static_cast<float>(group_left) + inset,
        static_cast<float>(cy - badge_sz / 2) + inset,
        static_cast<float>(group_left + badge_sz) - inset,
        static_cast<float>(cy - badge_sz / 2 + badge_sz) - inset);
    ComPtr<ID2D1StrokeStyle> round_stroke;
    const auto stroke_props = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                          D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    graphics.d2d->CreateStrokeStyle(&stroke_props, nullptr, 0, &round_stroke);
    draw_ui_glyph(*target.Get(), pen.brush(badge_fg), round_stroke.Get(), UiGlyph::Check,
                  check_r, badge_fg, std::max(1.5f, 1.65f * scale));

    const Rect text_rect{group_left + badge_sz + badge_gap, card.top,
                         std::min(card.right - inner_pad_x, group_left + badge_sz + badge_gap + draw_text_w + u(4)),
                         card.bottom};
    if (const auto layout = graphics.layout(text, font_size, true, static_cast<float>(text_rect.width()), static_cast<float>(text_rect.height()))) {
        layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        target->DrawTextLayout(D2D1::Point2F(static_cast<float>(text_rect.left), static_cast<float>(text_rect.top)),
                               layout.Get(), pen.brush(theme.ink_primary));
    }
    if (FAILED(target->EndDraw())) return;

    const auto window = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        notice_class, text, WS_POPUP, left, top, total_w, total_h, nullptr, nullptr, type.hInstance, this);
    if (!window) { close(); return; }

    POINT dst{left, top};
    SIZE sz{total_w, total_h};
    POINT src{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(window, nullptr, &dst, &sz, dib.dc(), &src, 0, &blend, ULW_ALPHA) ||
        !SetTimer(window, dismiss_notice, static_cast<UINT>(tenths) * 100u, nullptr)) {
        close();
        return;
    }
    set_excluded_from_capture(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
}

void BriefNotice::close() {
    if (window_) DestroyWindow(window_);
}

LRESULT CALLBACK BriefNotice::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* notice = static_cast<BriefNotice*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        notice->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(notice));
    }
    const auto notice = reinterpret_cast<BriefNotice*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!notice) return DefWindowProcW(window, message, wp, lp);
    switch (message) {
    case WM_NCDESTROY:
        notice->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_TIMER:
        if (wp == dismiss_notice) { notice->close(); return 0; }
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
