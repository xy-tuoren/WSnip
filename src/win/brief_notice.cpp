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

    const int pad = u(8); // Room for crisp anti-aliased soft drop shadow.
    const int pill_w = std::min(area.width() - pad * 2, std::max(u(144), text_width + u(42)));
    const int pill_h = std::min(area.height() - pad * 2, u(38));
    if (pill_w <= u(24) || pill_h <= u(16)) return;
    const int total_w = pill_w + pad * 2;
    const int total_h = pill_h + pad * 2;
    const int left = area.left + (area.width() - total_w) / 2;
    const int top = std::max(area.top, area.bottom - total_h - u(16));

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
    const Rect pill{pad, pad, pad + pill_w, pad + pill_h};
    paint_porcelain_panel(pen, pill, pill_h * 0.5f, theme, scale, true);

    // Subtle accent status dot on the left matching MSnip's ToastHUD capsule.
    const int dot_x = pill.left + u(15);
    const int dot_y = pill.top + pill.height() / 2;
    pen.circle({dot_x, dot_y}, 3.2f * scale, theme.contrast ? theme.ink_primary : theme.accent);

    const Rect text_rect{pill.left + u(24), pill.top, pill.right - u(14), pill.bottom};
    pen.centered(text_rect, text, font_size, theme.ink_primary, true);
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
