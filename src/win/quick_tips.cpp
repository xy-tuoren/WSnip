#include "win/quick_tips.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>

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
     L"结果与预览窗口支持置顶固定，避免切换应用时被遮挡或自动收起。",
     L"Pin result and preview windows to keep them floating above other apps."},
    {1, 0xff4da3ff, 0xff0a6ef0,
     L"贴图选字", L"Live text on pins",
     L"悬停贴图即可直接划选复制文字；按住 Alt 拖动或用工具栏移动贴图。",
     L"Hover a pin to select and copy text. Hold Alt or use the move handle to drag."},
    {2, 0xff2dd4bf, 0xff00897b,
     L"暂存架预览", L"Shelf preview",
     L"选中暂存架图片按 Space 或右键即可暗房预览，支持滚轮缩放与 ← → 翻页。",
     L"Press Space or right-click an item on the shelf to zoom, pan, and browse."},
    {3, 0xffa78bfa, 0xff6d4aff,
     L"终端粘贴路径", L"Paste paths in terminal",
     L"截图后在 Windows 终端按 Ctrl+V，可自动粘贴临时 PNG 文件的绝对路径。",
     L"Press Ctrl+V in Windows Terminal to paste the temporary PNG path automatically."},
    {4, 0xffff6b81, 0xffe03e52,
     L"逐级退出截图", L"Layered capture exit",
     L"截图中按 Esc 或右键逐级退回，按 Q 直接退出截图覆盖层。",
     L"Press Esc or right-click to step back, or press Q to exit capture immediately."},
    {5, 0xff34d399, 0xff0d9468,
     L"识字直拷", L"Smart OCR copy",
     L"短文默认静默复制，长文或表格打开双栏；确认时按住 Alt 可临时切换。",
     L"Short text copies silently while long text or tables open review. Hold Alt to flip."},
    {6, 0xff64d2ff, 0xff087eab,
     L"划词动作条与提示", L"Selection bar & notices",
     L"可在「设置 › 识字与翻译」启用 10 项划词动作条，或在通用页将通知时长设为 0 关闭提示。",
     L"Enable the 10-action selection bar in OCR & Translation, or set notices to 0s in General."},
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

    void paint() {
        PAINTSTRUCT ps{};
        BeginPaint(window, &ps);
        struct End { HWND w; PAINTSTRUCT& p; ~End() { EndPaint(w, &p); } } end{window, ps};
        if (!surface.open(graphics, window, {}, false)) return;
        auto& target = *surface.target.Get();
        const auto size = target.GetPixelSize();
        const auto theme = UiTheme::load(prefs.appearance, prefs.surface_style);
        const float scale = dpi / 96.0f;
        const bool zh = prefs.chinese();

        target.BeginDraw();
        target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        target.Clear(theme.canvas_bg);
        Painter pen(target, graphics);

        const int w = static_cast<int>(size.width);
        const int pad_x = u(22);

        // Header badge & title
        const Rect badge{w / 2 - u(20), u(16), w / 2 + u(20), u(56)};
        paint_primary_cta(pen, badge, 11.0f * scale, theme, false, false, scale);
        pen.centered(badge, L"W", 20.0f * scale, theme.on_accent, true);

        pen.centered({pad_x, u(62), w - pad_x, u(88)}, prefs.label(L"使用提示", L"Quick Tips"),
                     17.0f * scale, theme.ink_primary, true);

        // Tip cards container
        const int card_top = u(96);
        const int row_h = u(48);
        const int row_gap = u(6);
        const int card_h = static_cast<int>(quick_tips_entries.size()) * (row_h + row_gap) + u(10);
        const Rect card{pad_x, card_top, w - pad_x, card_top + card_h};
        paint_surface_card(pen, card, 12.0f * scale, theme, scale);

        int y = card.top + u(8);
        for (size_t i = 0; i < quick_tips_entries.size(); ++i) {
            const auto& entry = quick_tips_entries[i];
            const int icon_size = u(32);
            const Rect icon_box{card.left + u(12), y + (row_h - icon_size) / 2,
                                card.left + u(12) + icon_size, y + (row_h - icon_size) / 2 + icon_size};
            D2D1_COLOR_F accent = theme.contrast ? theme.ink_primary : color(theme.dark ? entry.dark_accent : entry.light_accent);
            D2D1_COLOR_F tint = accent;
            tint.a = theme.contrast ? 0.0f : (theme.dark ? 0.16f : 0.12f);
            if (!theme.contrast) pen.round(icon_box, 8.5f * scale, tint);
            else pen.round_border(icon_box, 8.5f * scale, theme.border_strong, 1.0f * scale);
            draw_tip_badge_icon(pen, entry.icon, {icon_box.left + icon_box.width() / 2, icon_box.top + icon_box.height() / 2}, dpi, accent);

            const int text_x = icon_box.right + u(12);
            const int text_w = std::max(u(80), card.right - u(12) - text_x);
            if (const auto t_layout = graphics.layout(zh ? entry.title_zh : entry.title_en, 13.0f * scale, true,
                                                      static_cast<float>(text_w), static_cast<float>(u(20)))) {
                target.DrawTextLayout(D2D1::Point2F(static_cast<float>(text_x), static_cast<float>(y + u(2))),
                                      t_layout.Get(), pen.brush(theme.ink_primary));
            }
            if (const auto d_layout = graphics.layout(zh ? entry.detail_zh : entry.detail_en, 11.4f * scale, false,
                                                      static_cast<float>(text_w), static_cast<float>(u(30)))) {
                d_layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                target.DrawTextLayout(D2D1::Point2F(static_cast<float>(text_x), static_cast<float>(y + u(19))),
                                      d_layout.Get(), pen.brush(theme.ink_secondary));
            }
            if (i + 1 < quick_tips_entries.size()) {
                const int div_y = y + row_h + row_gap / 2;
                pen.line({text_x, div_y}, {card.right - u(14), div_y}, theme.divider, 1.0f);
            }
            y += row_h + row_gap;
        }

        const int hint_y = card.bottom + u(52);
        pen.centered({pad_x, hint_y, w - pad_x, hint_y + u(18)},
                     prefs.label(L"随时可在「设置 › 通用」左下角点「使用提示」重新查看",
                                 L"Reopen anytime via \"Quick tips\" in General settings"),
                     11.0f * scale, theme.ink_muted, false);

        if (FAILED(target.EndDraw())) surface.reset();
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
    case WM_DRAWITEM:
        if (lp && wp == ok_button_id) {
            try { state->draw_ok_button(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
            catch (...) { state->button_target.Reset(); }
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
            state->done = true;
            DestroyWindow(hwnd);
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
        state->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_NCDESTROY:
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
    const auto u = [&](int v) { return dip(v, state.dpi); };

    const int client_w = u(496);
    const int client_h = u(558);
    RECT window_rc{0, 0, client_w, client_h};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const DWORD ex_style = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    AdjustWindowRectExForDpi(&window_rc, style, FALSE, ex_style, static_cast<UINT>(state.dpi));
    const int total_w = window_rc.right - window_rc.left;
    const int total_h = window_rc.bottom - window_rc.top;
    const auto area = work_area(anchor);
    const int x = std::clamp(anchor.x - total_w / 2, area.left, std::max(area.left, area.right - total_w));
    const int y = std::clamp(anchor.y - total_h / 2, area.top, std::max(area.top, area.bottom - total_h));

    HWND hwnd = CreateWindowExW(ex_style, tips_class, prefs.label(L"WSnip 使用提示", L"WSnip Quick Tips"),
                                style, x, y, total_w, total_h, owner, nullptr, instance, &state);
    if (!hwnd) return;
    apply_window_chrome(hwnd, prefs.appearance, prefs.surface_style, SurfaceRole::Window);

    const int btn_w = u(168), btn_h = u(32);
    const int btn_y = client_h - u(66);
    state.ok_button = CreateWindowExW(0, L"BUTTON", prefs.label(L"知道了", L"Got it"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        (client_w - btn_w) / 2, btn_y, btn_w, btn_h, hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(ok_button_id)), instance, nullptr);
    if (state.ok_button) SetWindowSubclass(state.ok_button, ok_proc, 1, reinterpret_cast<DWORD_PTR>(&state));

    const bool owner_was_enabled = owner && IsWindowEnabled(owner);
    if (owner_was_enabled) EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd);
    if (state.ok_button) SetFocus(state.ok_button);

    MSG msg{};
    BOOL ret{};
    while (!state.done && (ret = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
            state.done = true;
            DestroyWindow(hwnd);
            break;
        }
        if (state.window && IsDialogMessageW(state.window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ret == 0) PostQuitMessage(static_cast<int>(msg.wParam));
    if (state.window) DestroyWindow(state.window);
    if (owner_was_enabled && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

} // namespace wsnip::win
