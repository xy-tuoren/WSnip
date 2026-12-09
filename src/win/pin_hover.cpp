#include "win/pin.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto tools_class = L"WSnip.PinTools";
constexpr int slots = 7;
constexpr DWORD hide_delay = 200;

void track_leave(HWND window) {
    TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
    TrackMouseEvent(&event);
}

COLORREF rgb(D2D1_COLOR_F c) {
    return RGB(static_cast<int>(c.r * 255 + 0.5f), static_cast<int>(c.g * 255 + 0.5f),
               static_cast<int>(c.b * 255 + 0.5f));
}
} // namespace

void Pin::show_tools(bool keyboard) {
    if (passthrough_ || closed_ || drag_ != Drag::None || !IsWindowVisible(hwnd_)) return;
    if (!tracking_tools_ && !keyboard && !hovered_resize_band_) {
        track_leave(hwnd_);
        tracking_tools_ = true;
        update_glow();
    }
    if (!toolbar_) {
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = dispatch_tools;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = tools_class;
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        const auto title = prefs_.label(L"贴图工具栏", L"Pin tools");
        toolbar_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, tools_class, title,
            WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, hwnd_, nullptr, cls.hInstance, this);
        if (!toolbar_) return;
        set_excluded_from_capture(toolbar_);
        const auto corners = DWMWCP_ROUND;
        DwmSetWindowAttribute(toolbar_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        tooltips_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            toolbar_, nullptr, cls.hInstance, nullptr);
        constexpr struct { Action action; const wchar_t* zh; const wchar_t* en; } buttons[]{
            {MovePin, L"拖动贴图 · 方向键也可移动", L"Move pin · Drag or use arrow keys"},
            {Edit, L"标注贴图", L"Annotate pin"},
            {Ocr, L"离线识字", L"Offline OCR"},
            {Translate, L"翻译图片", L"Translate image"},
            {Copy, L"复制图片", L"Copy image"},
            {Save, L"保存图片 · Shift 点击另存为", L"Save image · Shift-click to save as"},
            {Close, L"关闭贴图", L"Close pin"},
        };
        for (const auto& item : buttons) {
            const auto label = prefs_.label(item.zh, item.en);
            const auto window = CreateWindowExW(0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                0, 0, 0, 0, toolbar_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(item.action)), cls.hInstance, nullptr);
            if (!window || !SetWindowSubclass(window, dispatch_tool_button, 1, reinterpret_cast<DWORD_PTR>(this))) {
                hide_tools();
                return;
            }
            if (tooltips_) {
                TOOLINFOW tool{};
                tool.cbSize = sizeof(tool);
                tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                tool.hwnd = toolbar_;
                tool.uId = reinterpret_cast<UINT_PTR>(window);
                tool.lpszText = const_cast<wchar_t*>(label);
                SendMessageW(tooltips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            }
        }
        ImmAssociateContextEx(toolbar_, nullptr, IACE_CHILDREN);
        place_tools();
        SetWindowPos(toolbar_, nullptr, 0, 0, 0, 0,
                     SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE);
        if (keyboard) update_glow();
    }
    if (keyboard) {
        SetForegroundWindow(toolbar_);
        if (GetForegroundWindow() == toolbar_) SetFocus(GetWindow(toolbar_, GW_CHILD));
    }
}

void Pin::hide_tools() {
    if (hwnd_) KillTimer(hwnd_, hide_tools_timer);
    if (tooltips_) DestroyWindow(std::exchange(tooltips_, nullptr));
    const auto previous = std::exchange(toolbar_, nullptr);
    if (previous) DestroyWindow(previous);
    hovered_tool_ = nullptr;
    tool_renderer_.Reset();
    if (previous) update_glow();
}

void Pin::place_tools() {
    const auto pin = capture_bounds();
    const auto center = handle_point(pin, Handle::None);
    const auto area = work_area(center);
    const auto dpi = monitor_dpi(center);
    if (area.empty() || !toolbar_) return;
    const int pad = dip(4, dpi);
    const int cell = std::clamp((area.width() - 2 * pad) / slots, 1, dip(26, dpi));
    const int height = dip(30, dpi);
    const int width = cell * slots + 2 * pad;
    const int x = std::clamp(center.x - width / 2, area.left, area.right - width);
    const int gap = dip(3, dpi);
    int y = pin.top - height - gap;
    if (y < area.top) y = pin.bottom + gap;
    if (y + height > area.bottom) y = pin.top + gap;
    y = std::clamp(y, area.top, std::max(area.top, area.bottom - height));
    SetWindowPos(toolbar_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    int left = pad;
    for (auto child = GetWindow(toolbar_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        MoveWindow(child, left, dip(2, dpi), cell, height - dip(4, dpi), TRUE);
        left += cell;
    }
    InvalidateRect(toolbar_, nullptr, TRUE);
}

void Pin::defer_hiding_tools() {
    if (toolbar_) SetTimer(hwnd_, hide_tools_timer, hide_delay, nullptr);
}

void Pin::check_tools_pointer() {
    KillTimer(hwnd_, hide_tools_timer);
    if (!toolbar_ || dragging_from_tools_ || GetForegroundWindow() == toolbar_) return;
    const auto cursor = screen_cursor();
    const auto exposed = GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT);
    if (exposed != hwnd_ && exposed != toolbar_ && (!hovered_resize_band_ || exposed != hovered_resize_band_)) hide_tools();
}

LRESULT CALLBACK Pin::dispatch_tools(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto pin = reinterpret_cast<Pin*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!pin || pin->toolbar_ != window) return DefWindowProcW(window, msg, wp, lp);
    try { return pin->tools_message(msg, wp, lp); }
    catch (...) { pin->defer_hiding_tools(); return 0; }
}

LRESULT Pin::tools_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: {
        RECT client{};
        GetClientRect(toolbar_, &client);
        const auto background = CreateSolidBrush(rgb(Palette::load(prefs_.appearance).panel));
        if (background) {
            FillRect(reinterpret_cast<HDC>(wp), &client, background);
            DeleteObject(background);
        }
        return TRUE;
    }
    case WM_DRAWITEM:
        if (lp) draw_tool(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: track_leave(toolbar_); return 0;
    case WM_MOUSELEAVE: defer_hiding_tools(); return 0;
    case WM_ACTIVATE: if (LOWORD(wp) == WA_INACTIVE) defer_hiding_tools(); break;
    case WM_CLOSE: hide_tools(); return 0;
    case WM_COMMAND: {
        if (!lp || HIWORD(wp) != BN_CLICKED) break;
        const auto action = static_cast<Action>(LOWORD(wp));
        if (action == MovePin) break;
        hide_tools();
        invoke(action == Save && GetKeyState(VK_SHIFT) < 0 ? SaveAs : action);
        return 0;
    }
    }
    return DefWindowProcW(toolbar_, msg, wp, lp);
}

LRESULT CALLBACK Pin::dispatch_tool_button(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    auto& pin = *reinterpret_cast<Pin*>(ref);
    const bool move = GetDlgCtrlID(window) == MovePin;
    switch (msg) {
    case WM_MOUSEMOVE:
        if (pin.dragging_from_tools_ && move) { pin.drag_to(screen_cursor()); return 0; }
        if (pin.hovered_tool_ != window) {
            const auto previous = std::exchange(pin.hovered_tool_, window);
            if (previous) InvalidateRect(previous, nullptr, FALSE);
            InvalidateRect(window, nullptr, FALSE);
            track_leave(window);
        }
        break;
    case WM_MOUSELEAVE:
        if (pin.hovered_tool_ == window) { pin.hovered_tool_ = nullptr; InvalidateRect(window, nullptr, FALSE); }
        pin.defer_hiding_tools();
        break;
    case WM_LBUTTONDOWN:
        if (move) {
            pin.anchor_ = screen_cursor();
            pin.start_ = pin.capture_bounds();
            pin.grip_ = Handle::None;
            SetCapture(window);
            pin.dragging_from_tools_ = GetCapture() == window;
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (pin.dragging_from_tools_ && move) { pin.drag_to(screen_cursor()); ReleaseCapture(); return 0; }
        break;
    case WM_CAPTURECHANGED:
        if (move) { pin.dragging_from_tools_ = false; pin.defer_hiding_tools(); }
        break;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { pin.hide_tools(); return 0; }
        if (wp == VK_RETURN) { SendMessageW(window, BM_CLICK, 0, 0); return 0; }
        if (wp == VK_TAB) {
            SetFocus(GetNextDlgTabItem(pin.toolbar_, window, GetKeyState(VK_SHIFT) < 0));
            return 0;
        }
        if (move && wp >= VK_LEFT && wp <= VK_DOWN) {
            const auto frame = pin.capture_bounds();
            const auto step = dip(10, static_cast<int>(GetDpiForWindow(window)));
            const Point delta{wp == VK_LEFT ? -step : wp == VK_RIGHT ? step : 0,
                              wp == VK_UP ? -step : wp == VK_DOWN ? step : 0};
            SetWindowPos(pin.hwnd_, nullptr, frame.left + delta.x, frame.top + delta.y, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        if (pin.handle_action_key(wp, lp)) return 0;
        break;
    }
    return DefSubclassProc(window, msg, wp, lp);
}

void Pin::draw_tool(const DRAWITEMSTRUCT& button) {
    if (!tool_renderer_) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &tool_renderer_))) return;
    }
    if (FAILED(tool_renderer_->BindDC(button.hDC, &button.rcItem))) return;
    const auto palette = Palette::load(prefs_.appearance);
    const Rect space{0, 0, button.rcItem.right - button.rcItem.left, button.rcItem.bottom - button.rcItem.top};
    const auto dpi = static_cast<int>(GetDpiForWindow(toolbar_));
    auto& target = *tool_renderer_.Get();
    target.BeginDraw();
    target.Clear(palette.panel);
    Painter pen(target, graphics_);
    const bool pressed = button.itemState & ODS_SELECTED;
    const auto fill = pressed ? palette.selected : palette.hover;
    const auto radius = static_cast<float>(dip(4, dpi));
    if (pressed || hovered_tool_ == button.hwndItem) pen.round(space.inflated(-1), radius, fill);
    if (button.itemState & ODS_FOCUS) pen.round_border(space.inflated(-1), radius, palette.blue);
    const auto center = handle_point(space, Handle::None);
    auto item = Item::Pointer;
    switch (button.CtlID) {
    case MovePin: {
        const int r = dip(6, dpi), a = dip(3, dpi);
        for (const auto dir : {Point{1, 0}, Point{-1, 0}, Point{0, 1}, Point{0, -1}}) {
            const Point end{center.x + r * dir.x, center.y + r * dir.y};
            pen.line(center, end, palette.blue, 1.4f);
            pen.line(end, {end.x - a * dir.x + a * dir.y, end.y - a * dir.y - a * dir.x}, palette.blue, 1.4f);
            pen.line(end, {end.x - a * dir.x - a * dir.y, end.y - a * dir.y + a * dir.x}, palette.blue, 1.4f);
        }
        break;
    }
    case Edit: item = Item::Pen; break;
    case Ocr: item = Item::Ocr; break;
    case Translate: item = Item::Translate; break;
    case Copy: item = Item::Clipboard; break;
    case Save: item = Item::Save; break;
    case Close: item = Item::Cancel; break;
    }
    if (item != Item::Pointer) draw_tool_icon(pen, item, center, dpi, palette.ink);
    if (FAILED(target.EndDraw())) tool_renderer_.Reset();
}

} // namespace wsnip::win
