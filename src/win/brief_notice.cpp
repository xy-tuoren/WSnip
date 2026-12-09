#include "win/brief_notice.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"

namespace wsnip::win {
namespace {
constexpr auto notice_class = L"WSnip.BriefNotice";
constexpr UINT_PTR dismiss_notice = 1;

COLORREF color_ref(D2D1_COLOR_F color) {
    return RGB(color.r * 255.f + .5f, color.g * 255.f + .5f, color.b * 255.f + .5f);
}
} // namespace

void BriefNotice::present(const wchar_t* text, Point anchor, Appearance appearance, int tenths) {
    close();
    if (tenths <= 0) return;
    const auto area = work_area(anchor);
    if (area.empty()) return;
    const auto dpi = monitor_dpi(anchor);
    const auto u = [dpi](int value) { return dip(value, dpi); };

    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = notice_class;
    type.lpfnWndProc = dispatch;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    font_ = CreateFontW(-u(14), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    auto dc = GetDC(nullptr);
    SIZE measured{};
    if (dc) {
        const auto old = font_ ? SelectObject(dc, font_) : nullptr;
        GetTextExtentPoint32W(dc, text, lstrlenW(text), &measured);
        if (old) SelectObject(dc, old);
        ReleaseDC(nullptr, dc);
    }
    const int width = std::min(area.width(), std::max(u(140), static_cast<int>(measured.cx) + u(36)));
    const int height = std::min(area.height(), u(38));
    const auto left = area.left + (area.width() - width) / 2;
    const auto top = std::max(area.top, area.bottom - height - u(22));
    palette_ = Palette::load(appearance);
    const auto window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        notice_class, text, WS_POPUP, left, top, width, height, nullptr, nullptr, type.hInstance, this);
    if (!window || !SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA) || !SetTimer(window, dismiss_notice, tenths * 100, nullptr)) {
        close();
        return;
    }
    const auto corners = CreateRoundRectRgn(0, 0, width, height, u(12), u(12));
    if (corners && !SetWindowRgn(window, corners, FALSE)) DeleteObject(corners);
    set_excluded_from_capture(window);
    ShowWindow(window, SW_SHOWNOACTIVATE);
}

void BriefNotice::close() {
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    font_ = nullptr;
}

void BriefNotice::paint(HWND window) {
    PAINTSTRUCT ps{};
    const auto dc = BeginPaint(window, &ps);
    RECT area{};
    GetClientRect(window, &area);
    SetDCBrushColor(dc, color_ref(palette_.panel));
    FillRect(dc, &area, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, color_ref(palette_.edge));
    FrameRect(dc, &area, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color_ref(palette_.ink));
    const auto old = font_ ? SelectObject(dc, font_) : nullptr;
    wchar_t text[160]{};
    const auto length = GetWindowTextW(window, text, static_cast<int>(std::size(text)));
    DrawTextW(dc, text, length, &area, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (old) SelectObject(dc, old);
    EndPaint(window, &ps);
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
    case WM_PAINT: notice->paint(window); return 0;
    case WM_TIMER:
        if (wp == dismiss_notice) { notice->close(); return 0; }
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
