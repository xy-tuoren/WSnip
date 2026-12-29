#include "win/settings.hpp"
#include "win/screen.hpp"
#include "win/settings_control_ids.hpp"

#include <cmath>

namespace wsnip::win {
namespace {
constexpr auto help_class = L"WSnip.SelectionHelp";
}

bool Settings::hide_selection_help() {
    if (!header_.help_window) return false;
    DestroyWindow(header_.help_window);
    return true;
}

void Settings::show_selection_help(bool clicked) {
    const auto button = GetDlgItem(hwnd_, SelectionHelpId);
    if (!button || !prefs_.selection_bubble || !(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE)) return;
    if (clicked && header_.help_tracking) {
        TRACKMOUSEEVENT stop{sizeof(stop), TME_CANCEL | TME_HOVER, button, 0};
        TrackMouseEvent(&stop);
    }
    if (header_.help_window) {
        if (clicked && header_.help_pinned) hide_selection_help();
        else if (clicked) header_.help_pinned = true;
        return;
    }
    RECT anchor{};
    if (!GetWindowRect(button, &anchor)) return;
    const Point center{(anchor.left + anchor.right) / 2, (anchor.top + anchor.bottom) / 2};
    const auto work = work_area(center);
    const float scale = dpi_ / 96.0f;
    const int pad_x = units(10), pad_y = units(6), shadow = units(8), gap = units(6);
    RECT frame{};
    if (!GetWindowRect(hwnd_, &frame)) return;
    const auto horizontal = intersect(work, rect(frame));
    const auto limit = horizontal.width() > units(200) ? horizontal : work;
    // The switch spans the row. Place the bubble in the free space before
    // its track so both the heading and the shortcut above stay usable.
    RECT row{};
    const int beside = static_cast<int>(anchor.right);
    const int available = GetWindowRect(GetDlgItem(hwnd_, SelectionBubbleId), &row)
        ? std::min(limit.right, static_cast<int>(row.right) - units(40)) - beside - 2 * (shadow + pad_x) : 0;
    const bool inline_help = beside >= limit.left && available >= units(96);
    const int text_limit = std::min(units(460), inline_help ? available : limit.width() - 2 * (shadow + pad_x + gap));
    if (text_limit <= 0) return;
    // Keep a keyboard chord on one line whenever it fits. The accessible
    // description and the popup title retain the ordinary shortcut text.
    std::wstring display;
    for (const auto c : header_.selection_help) {
        if (c == L'+') display += L"\u2060+\u2060";
        else display += c;
    }
    const auto layout = graphics_.layout(display, 12.5f * scale, false,
                                         static_cast<float>(text_limit), static_cast<float>(work.height()));
    if (!layout) return;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return;
    const int width = static_cast<int>(std::ceil(metrics.width)) + 2 * (shadow + pad_x);
    const int height = static_cast<int>(std::ceil(metrics.height)) + 2 * (shadow + pad_y);
    if (height > work.height() || width > limit.width()) return;
    const int left = std::clamp(inline_help ? beside : center.x - width / 2, limit.left, limit.right - width);
    const int above = static_cast<int>(anchor.top) - height - gap + shadow;
    const int below = static_cast<int>(anchor.bottom) + gap - shadow;
    const int aligned = center.y - std::min(height / 2, units(20) + shadow);
    const int preferred = inline_help ? aligned : (above >= work.top ? above : below);
    const int top = std::clamp(preferred, work.top, work.bottom - height);

    BgraDib dib;
    if (!dib.resize({width, height})) return;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    ComPtr<ID2D1DCRenderTarget> target;
    const RECT full{0, 0, width, height};
    if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &target)) || FAILED(target->BindDC(dib.dc(), &full))) return;
    target->BeginDraw();
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    Painter pen(*target.Get(), graphics_);
    const Rect card{shadow, shadow, width - shadow, height - shadow};
    const float radius = 7.5f * scale;
    if (!colors_.contrast) {
        for (int i = 5; i > 0; --i)
            pen.round(card.inflated(units(i)).offset(0, units(2)), radius + i * scale, color(0x0a000000));
    }
    pen.round(card, radius, colors_.contrast ? colors_.card_bg : color(0xf71a1f29));
    pen.round_border(card, radius, colors_.contrast ? colors_.ink_primary : color(0x30ffffff), scale);
    target->DrawTextLayout(D2D1::Point2F(float(shadow + pad_x), float(shadow + pad_y)), layout.Get(),
                           pen.brush(colors_.contrast ? colors_.ink_primary : color(0xfff6f8fb)));
    if (FAILED(target->EndDraw())) return;

    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpfnWndProc = selection_help_message;
    type.lpszClassName = help_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    header_.help_window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, help_class,
        header_.selection_help.c_str(), WS_POPUP, left, top, width, height, hwnd_, nullptr, type.hInstance, this);
    if (!header_.help_window) return;
    header_.help_pinned = clicked;
    POINT dest{left, top}, origin{};
    SIZE size{width, height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    if (!UpdateLayeredWindow(header_.help_window, nullptr, &dest, &size, dib.dc(), &origin, 0, &blend, ULW_ALPHA)) {
        hide_selection_help();
        return;
    }
    ShowWindow(header_.help_window, SW_SHOWNOACTIVATE);
}

LRESULT CALLBACK Settings::selection_help_message(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* owner = reinterpret_cast<Settings*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!owner) return DefWindowProcW(window, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        owner->hide_selection_help();
        return 0;
    case WM_NCDESTROY:
        owner->header_.help_window = nullptr;
        owner->header_.help_pinned = false;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

} // namespace wsnip::win
