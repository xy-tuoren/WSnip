#include "win/quick_tips.hpp"

#include "win/msaa_properties.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>

namespace wsnip::win {
namespace {

constexpr auto tips_class = L"WSnip.QuickTips";
constexpr int ok_button_id = IDOK;

struct TipEntry {
    int icon;
    uint32_t dark_accent;
    uint32_t light_accent;
    const wchar_t* title_zh;
    const wchar_t* title_en;
    const wchar_t* detail_zh;
    const wchar_t* detail_en;
};

constexpr std::array<TipEntry, 7> quick_tips_entries{{
    {0, 0xffff9f0a, 0xffe67e00,
     L"窗口固定", L"Pin windows",
     L"点右上角的图钉即可固定设置或预览窗口，切换应用时仍然可见。",
     L"Use the pin at the top right to keep Settings or a preview above other apps."},
    {1, 0xff4da3ff, 0xff0a6ef0,
     L"贴图选字", L"Live text on pins",
     L"悬停贴图即可直接划选复制文字；按住 Alt 拖动或用工具栏移动贴图。",
     L"Hover a pin to select and copy text. Hold Alt or use the move handle to drag."},
    {2, 0xff2dd4bf, 0xff00897b,
     L"暂存架预览", L"Shelf preview",
     L"选中暂存架图片按 Space 或右键即可暗房预览，支持滚轮缩放与 ← → 翻页。",
     L"Press Space or right-click an item on the shelf to zoom, pan, and browse."},
    {3, 0xffa78bfa, 0xff6d4aff,
     L"终端粘贴", L"Paste paths in terminal",
     L"截图后在 Windows 终端按 Ctrl+V，可自动粘贴临时 PNG 文件的绝对路径。",
     L"Press Ctrl+V in Windows Terminal to paste the temporary PNG path automatically."},
    {4, 0xffff6b81, 0xffe03e52,
     L"退出截图", L"Exit capture",
     L"截图中按 Esc 或右键逐级退回，按 Q 直接退出截图覆盖层。",
     L"Press Esc or right-click to step back, or press Q to exit capture immediately."},
    {5, 0xff34d399, 0xff0d9468,
     L"识字直拷", L"Smart OCR copy",
     L"短文直接复制，长文或表格打开双栏。确认时按住 Alt 可临时切换。",
     L"Short text copies silently while long text or tables open review. Hold Alt to flip."},
    {6, 0xff64d2ff, 0xff087eab,
     L"操作提示", L"Notifications",
     L"在「设置 › 通用」将通知停留时间设为 0 秒，即可关闭日常提示。",
     L"Set the notification duration to 0 seconds in General settings to turn off routine notifications."},
}};

void draw_tip_badge_icon(Painter& pen, int kind, Point center, int dpi, D2D1_COLOR_F ink) {
    const float s = dpi / 96.0f;
    const float stroke = std::max(1.25f, 1.5f * s);
    auto& target = pen.target();
    const auto p = [&](float dx, float dy) { return D2D1::Point2F(center.x + dx * s, center.y + dy * s); };

    switch (kind) {
    case 0: // Pin
        draw_tool_icon(pen, Item::Pin, center, dpi, ink);
        break;
    case 1: // Live text viewfinder
        draw_tool_icon(pen, Item::Ocr, center, dpi, ink);
        break;
    case 2: { // Photo preview
        const D2D1_RECT_F r = D2D1::RectF(center.x - 6.0f * s, center.y - 4.8f * s, center.x + 6.0f * s, center.y + 4.8f * s);
        target.DrawRoundedRectangle(D2D1::RoundedRect(r, 1.6f * s, 1.6f * s), pen.brush(ink), stroke);
        target.FillEllipse(D2D1::Ellipse(p(-2.5f, -1.8f), 1.2f * s, 1.2f * s), pen.brush(ink));
        target.DrawLine(p(-4.5f, 3.2f), p(-0.5f, -0.5f), pen.brush(ink), stroke);
        target.DrawLine(p(-0.5f, -0.5f), p(2.0f, 1.8f), pen.brush(ink), stroke);
        target.DrawLine(p(1.2f, 1.2f), p(3.2f, -0.8f), pen.brush(ink), stroke);
        target.DrawLine(p(3.2f, -0.8f), p(4.8f, 3.2f), pen.brush(ink), stroke);
        break;
    }
    case 3: // Terminal >_
        target.DrawLine(p(-5.2f, -3.5f), p(-1.5f, 0.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-1.5f, 0.0f), p(-5.2f, 3.5f), pen.brush(ink), stroke);
        target.DrawLine(p(0.2f, 3.5f), p(5.2f, 3.5f), pen.brush(ink), stroke);
        break;
    case 4: // Undo / step back
        draw_tool_icon(pen, Item::Undo, center, dpi, ink);
        break;
    case 5: // Clipboard copy
        draw_tool_icon(pen, Item::Copy, center, dpi, ink);
        break;
    default: // Sparkle / tips
        target.DrawLine(p(0.0f, -5.8f), p(0.0f, 5.8f), pen.brush(ink), stroke);
        target.DrawLine(p(-5.8f, 0.0f), p(5.8f, 0.0f), pen.brush(ink), stroke);
        target.DrawLine(p(-3.0f, -3.0f), p(3.0f, 3.0f), pen.brush(ink), stroke * 0.85f);
        target.DrawLine(p(-3.0f, 3.0f), p(3.0f, -3.0f), pen.brush(ink), stroke * 0.85f);
        break;
    }
}

struct TipsState {
    explicit TipsState(const Preferences& p) : prefs(p) {}
    const Preferences& prefs;
    HWND window{};
    HWND ok_button{};
    Graphics graphics;
    WindowSurface surface;
    ComPtr<ID2D1DCRenderTarget> button_target;
    int dpi{96};
    bool hovered_ok{};
    bool done{};

    int u(int v) const { return dip(v, dpi); }

    void close() {
        done = true;
        if (!window) return;
        // A shortcut can freeze the desktop while DWM is still fading
        // this modal out, even after its HWND has been destroyed.
        const BOOL disable = TRUE;
        DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
        DestroyWindow(window);
    }

    struct Row {
        ComPtr<IDWriteTextLayout> title, detail;
        int top{}, height{};
    };
    std::array<Row, quick_tips_entries.size()> rows;
    ComPtr<IAccPropServices> accessibility;
    ComPtr<IWICBitmapSource> icon;
    int total{}, offset{}, page{}, remainder{};
    bool arranging{};
    static constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    static constexpr DWORD ex_style = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;

    void measure(int width) {
        const float scale = dpi / 96.0f;
        const auto text_width = static_cast<float>(std::max(1, width - u(22) * 2 - u(42)));
        int y = u(96);
        for (size_t i = 0; i < rows.size(); ++i) {
            auto& row = rows[i];
            const auto& tip = quick_tips_entries[i];
            row.title = graphics.layout(prefs.label(tip.title_zh, tip.title_en), 12.8f * scale, true, text_width);
            row.detail = graphics.layout(prefs.label(tip.detail_zh, tip.detail_en), 11.4f * scale, false, text_width);
            DWRITE_TEXT_METRICS metrics{};
            if (row.detail) {
                row.detail->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                row.detail->GetMetrics(&metrics);
            }
            row.top = y;
            row.height = u(18) + std::max(u(14), static_cast<int>(std::ceil(metrics.height)));
            y += row.height + u(12);
        }
        total = y + u(6); // 18 DIP between the last row and the footer.
    }

    Rect frame(Point center) {
        const auto area = work_area(center);
        RECT border{};
        AdjustWindowRectExForDpi(&border, style, FALSE, ex_style, static_cast<UINT>(dpi));
        const int extra = rect(border).width();
        const int width = std::min(area.width(), u(480) + extra);
        measure(width - extra);
        const int height = std::min(area.height(), total + u(66) + rect(border).height());
        const int x = std::clamp(center.x - width / 2, area.left, area.right - width);
        const int y = std::clamp(center.y - height / 2, area.top, area.bottom - height);
        return {x, y, x + width, y + height};
    }

    void arrange() {
        if (!ok_button || arranging) return;
        arranging = true;
        RECT client{};
        GetClientRect(window, &client);
        const int width = client.right;
        const int gutter = (GetWindowLongPtrW(window, GWL_STYLE) & WS_VSCROLL)
            ? GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(window)) : 0;
        measure(width + gutter);
        page = std::max(1, static_cast<int>(client.bottom) - u(66));
        if (total > page) measure(width + gutter - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(window)));
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, total - 1, static_cast<UINT>(page), offset, 0};
        offset = SetScrollInfo(window, SB_VERT, &info, TRUE);
        GetClientRect(window, &client);
        const int button_w = std::min(u(168), std::max(1, static_cast<int>(client.right) - u(24)));
        SetWindowPos(ok_button, nullptr, (client.right - button_w) / 2, page, button_w, u(30),
                     SWP_NOACTIVATE | SWP_NOZORDER);
        InvalidateRect(window, nullptr, FALSE);
        arranging = false;
    }

    void scroll_to(int value) {
        const int next = std::clamp(value, 0, std::max(0, total - page));
        if (next == offset) return;
        offset = next;
        SetScrollPos(window, SB_VERT, offset, TRUE);
        InvalidateRect(window, nullptr, FALSE);
    }

    bool navigate(WPARAM key) {
        switch (key) {
        case VK_HOME: scroll_to(0); break;
        case VK_END: scroll_to(total); break;
        case VK_PRIOR: scroll_to(offset - page); break;
        case VK_NEXT: scroll_to(offset + page); break;
        case VK_UP: scroll_to(offset - u(32)); break;
        case VK_DOWN: scroll_to(offset + u(32)); break;
        default: return false;
        }
        return true;
    }

    void describe() {
        if (FAILED(msaa::create(accessibility.GetAddressOf()))) return;
        std::wstring text;
        for (const auto& item : quick_tips_entries) {
            text.append(prefs.label(item.title_zh, item.title_en)).append(L"  ");
            text.append(prefs.label(item.detail_zh, item.detail_en)).append(L"\r\n");
        }
        accessibility->SetHwndPropStr(ok_button, msaa::client_id, CHILDID_SELF, msaa::description, text.c_str());
    }

    void draw(ID2D1RenderTarget& target) {
        const auto size = target.GetPixelSize();
        const auto theme = UiTheme::load(prefs.appearance, prefs.surface_style);
        const float scale = dpi / 96.0f;
        const int width = static_cast<int>(size.width);
        target.BeginDraw();
        target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target.Clear(theme.canvas_bg);
        Painter pen(target, graphics);
        target.PushAxisAlignedClip(box({0, 0, width, page}), D2D1_ANTIALIAS_MODE_ALIASED);
        const Rect badge{width / 2 - u(22), u(18) - offset, width / 2 + u(22), u(62) - offset};
        ComPtr<ID2D1Bitmap> bitmap;
        if (icon && SUCCEEDED(target.CreateBitmapFromWicBitmap(icon.Get(), nullptr, &bitmap))) {
            target.DrawBitmap(bitmap.Get(), box(badge));
        } else {
            paint_primary_cta(pen, badge, 11.0f * scale, theme, false, false, scale);
            pen.centered(badge, L"W", 20.0f * scale, theme.on_accent, true);
        }
        pen.centered({0, u(66) - offset, width, u(88) - offset}, prefs.label(L"使用提示", L"Quick Tips"),
                     16.5f * scale, theme.ink_primary, true);
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            const int y = row.top - offset;
            if (y + row.height <= 0 || y >= page) continue;
            const auto& entry = quick_tips_entries[i];
            const int top = y + (row.height - u(30)) / 2;
            const Rect icon_box{u(22), top, u(22) + u(30), top + u(30)};
            const auto accent = theme.contrast ? theme.ink_primary : color(theme.dark ? entry.dark_accent : entry.light_accent);
            auto tint = accent;
            tint.a = theme.dark ? 0.16f : 0.11f;
            if (theme.contrast) pen.round_border(icon_box, 8.5f * scale, theme.border_strong, scale);
            else pen.round(icon_box, 8.5f * scale, tint);
            draw_tip_badge_icon(pen, entry.icon, {icon_box.left + icon_box.width() / 2, top + icon_box.height() / 2}, dpi, accent);
            const int left = u(22) + u(42);
            if (row.title) target.DrawTextLayout(vector({left, y}), row.title.Get(), pen.brush(theme.ink_primary));
            if (row.detail) target.DrawTextLayout(vector({left, y + u(18)}), row.detail.Get(), pen.brush(theme.ink_secondary));
        }
        target.PopAxisAlignedClip();
        pen.centered({0, page + u(38), width, page + u(56)},
                     prefs.label(L"点设置右下角的「?」可重新查看", L"Reopen with ? at the bottom right of Settings"),
                     10.8f * scale, theme.ink_muted, false);
        if (FAILED(target.EndDraw())) surface.reset();
    }

    void paint(HDC print = nullptr) {
        if (print) {
            RECT area{};
            GetClientRect(window, &area);
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            ComPtr<ID2D1DCRenderTarget> dc;
            if (SUCCEEDED(graphics.d2d->CreateDCRenderTarget(&props, &dc)) && SUCCEEDED(dc->BindDC(print, &area)))
                draw(*dc.Get());
            return;
        }
        PAINTSTRUCT ps{};
        BeginPaint(window, &ps);
        struct End { HWND w; PAINTSTRUCT& p; ~End() { EndPaint(w, &p); } } end{window, ps};
        if (surface.open(graphics, window, {}, false)) draw(*surface.target.Get());
    }

    void draw_ok_button(const DRAWITEMSTRUCT& item) {
        if (!button_target) {
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            if (FAILED(graphics.d2d->CreateDCRenderTarget(&props, &button_target))) return;
        }
        if (FAILED(button_target->BindDC(item.hDC, &item.rcItem))) return;

        const auto theme = UiTheme::load(prefs.appearance, prefs.surface_style);
        const float scale = dpi / 96.0f;
        const Rect area{0, 0, item.rcItem.right - item.rcItem.left, item.rcItem.bottom - item.rcItem.top};
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const bool focused = (item.itemState & ODS_FOCUS) != 0;

        button_target->BeginDraw();
        button_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        button_target->Clear(theme.canvas_bg);
        Painter pen(*button_target.Get(), graphics);
        const Rect pill = area.inflated(-1);
        paint_primary_cta(pen, pill, 8.0f * scale, theme, hovered_ok, pressed, scale);
        if (focused) pen.round_border(pill, 8.0f * scale, theme.on_accent, 1.5f * scale);
        pen.centered(pill, prefs.label(L"知道了", L"Got it"), 13.0f * scale, theme.on_accent, true);
        if (FAILED(button_target->EndDraw())) button_target.Reset();
    }
};

LRESULT CALLBACK ok_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto* state = reinterpret_cast<TipsState*>(ref);
    switch (msg) {
    case WM_MOUSEMOVE:
        if (!state->hovered_ok) {
            TRACKMOUSEEVENT ev{sizeof(ev), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&ev);
            state->hovered_ok = true;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (state->hovered_ok) {
            state->hovered_ok = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_NCDESTROY:
        if (state->accessibility) {
            auto property = msaa::description;
            state->accessibility->ClearHwndProps(hwnd, msaa::client_id, CHILDID_SELF, &property, 1);
        }
        RemoveWindowSubclass(hwnd, ok_proc, id);
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

LRESULT CALLBACK tips_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* state = static_cast<TipsState*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        state->window = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    auto* state = reinterpret_cast<TipsState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: state->paint(); return 0;
    case WM_PRINTCLIENT: if (wp) state->paint(reinterpret_cast<HDC>(wp)); return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) state->arrange();
        return 0;
    case WM_DPICHANGED: {
        const auto proposed = rect(*reinterpret_cast<const RECT*>(lp));
        state->dpi = HIWORD(wp);
        const auto frame = state->frame({proposed.left + proposed.width() / 2, proposed.top + proposed.height() / 2});
        SetWindowPos(hwnd, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOACTIVATE | SWP_NOZORDER);
        state->arrange();
        return 0;
    }
    case WM_KEYDOWN:
        if (state->navigate(wp)) return 0;
        break;
    case WM_MOUSEWHEEL:
        state->remainder += GET_WHEEL_DELTA_WPARAM(wp);
        state->scroll_to(state->offset - state->remainder / WHEEL_DELTA * state->u(48));
        state->remainder %= WHEEL_DELTA;
        return 0;
    case WM_VSCROLL:
        switch (LOWORD(wp)) {
        case SB_LINEUP: state->navigate(VK_UP); break;
        case SB_LINEDOWN: state->navigate(VK_DOWN); break;
        case SB_PAGEUP: state->navigate(VK_PRIOR); break;
        case SB_PAGEDOWN: state->navigate(VK_NEXT); break;
        case SB_TOP: state->navigate(VK_HOME); break;
        case SB_BOTTOM: state->navigate(VK_END); break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: state->scroll_to(HIWORD(wp)); break;
        }
        return 0;
    case WM_DRAWITEM:
        if (lp && wp == ok_button_id) {
            try { state->draw_ok_button(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
            catch (...) { state->button_target.Reset(); }
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
            state->close();
            return 0;
        }
        break;
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
    case WM_SETTINGCHANGE:
        apply_window_chrome(hwnd, state->prefs.appearance, state->prefs.surface_style, SurfaceRole::Window);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        break;
    case WM_CLOSE:
        state->close();
        return 0;
    case WM_NCDESTROY:
        state->done = true;
        state->surface.reset();
        state->button_target.Reset();
        state->window = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

void show_quick_tips(HWND owner, const Preferences& prefs) {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    cls.lpfnWndProc = tips_proc;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = tips_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    TipsState state{prefs};
    if (!state.graphics.open()) return;

    const Point anchor = [&] {
        RECT r{};
        if (owner && GetWindowRect(owner, &r)) return Point{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        return screen_cursor();
    }();
    state.dpi = monitor_dpi(anchor);
    const auto frame = state.frame(anchor);
    HWND hwnd = CreateWindowExW(TipsState::ex_style, tips_class, prefs.label(L"WSnip 使用提示", L"WSnip Quick Tips"),
                                TipsState::style, frame.left, frame.top, frame.width(), frame.height(), owner, nullptr, instance, &state);
    if (!hwnd) return;
    apply_window_chrome(hwnd, prefs.appearance, prefs.surface_style, SurfaceRole::Window);
    if (const auto factory = imaging_factory()) {
        const auto icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON, 128, 128, 0));
        if (icon) {
            ComPtr<IWICBitmap> bitmap;
            if (SUCCEEDED(factory->CreateBitmapFromHICON(icon, &bitmap)))
                WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, bitmap.Get(), &state.icon);
            DestroyIcon(icon);
        }
    }
    state.ok_button = CreateWindowExW(0, L"BUTTON", prefs.label(L"知道了", L"Got it"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(ok_button_id)), instance, nullptr);
    if (!state.ok_button) { state.close(); return; }
    SetWindowSubclass(state.ok_button, ok_proc, 1, reinterpret_cast<DWORD_PTR>(&state));
    state.describe();
    state.arrange();

    const bool owner_was_enabled = owner && IsWindowEnabled(owner);
    if (owner_was_enabled) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd);
    if (state.ok_button) SetFocus(state.ok_button);

    MSG msg{};
    BOOL ret{};
    while (!state.done && (ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (msg.message == WM_KEYDOWN && state.navigate(msg.wParam)) continue;
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
            state.close();
            break;
        }
        if (state.window && IsDialogMessageW(state.window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ret == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    if (state.window) state.close();
    if (owner_was_enabled && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

} // namespace wsnip::win
