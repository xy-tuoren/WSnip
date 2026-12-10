#include "win/selection_bubble.hpp"

#include "win/result_window_frame.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/translation_selection.hpp"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto bubble_class = L"WSnip.SelectionBubble";
constexpr UINT_PTR hide_timer = 1;
constexpr UINT_PTR translate_after_focus_timer = 2;
constexpr UINT initial_timeout = 4500;
constexpr UINT leave_timeout = 1800;
constexpr UINT menu_timeout = 1500;
constexpr size_t selection_limit = 4000;

bool has_letter(std::wstring_view text) {
    if (text.empty() || text.size() > selection_limit) return false;
    std::array<WORD, selection_limit> types;
    if (!GetStringTypeW(CT_CTYPE1, text.data(), static_cast<int>(text.size()), types.data())) return false;
    return std::any_of(types.begin(), types.begin() + text.size(), [](WORD type) { return (type & C1_ALPHA) != 0; });
}

POINT position_from(LPARAM value) {
    const auto bits = std::bit_cast<uint64_t>(value);
    return {std::bit_cast<LONG>(static_cast<uint32_t>(bits)), std::bit_cast<LONG>(static_cast<uint32_t>(bits >> 32))};
}

HWND focus_for(HWND window) {
    if (!window || GetForegroundWindow() != window) return nullptr;
    DWORD process{};
    const auto thread = GetWindowThreadProcessId(window, &process);
    if (!thread || process == GetCurrentProcessId()) return nullptr;
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    return GetGUIThreadInfo(thread, &info) ? info.hwndFocus : nullptr;
}

bool apply_round_region(HWND window, int diameter) {
    const auto shape = CreateEllipticRgn(0, 0, diameter, diameter);
    if (!shape) return false;
    if (SetWindowRgn(window, shape, TRUE)) return true; // The window owns the region on success.
    DeleteObject(shape);
    return false;
}
} // namespace

SelectionBubble* SelectionBubble::listener_{};

SelectionBubble::~SelectionBubble() { enable(nullptr, false); }

bool SelectionBubble::enable(HWND host, bool enabled) {
    if (!enabled) {
        if (mouse_) UnhookWindowsHookEx(std::exchange(mouse_, nullptr));
        if (foreground_) UnhookWinEvent(std::exchange(foreground_, nullptr));
        if (listener_ == this) listener_ = nullptr;
        dismiss();
        down_.reset();
        click_.reset();
        host_ = nullptr;
        return true;
    }
    if (mouse_) return true;
    if (!host || listener_) return false;
    host_ = host;
    listener_ = this;
    mouse_ = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook, GetModuleHandleW(nullptr), 0);
    foreground_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foreground_hook, 0, 0,
                                  WINEVENT_OUTOFCONTEXT);
    if (mouse_ && foreground_) return true;
    enable(nullptr, false);
    return false;
}

LRESULT CALLBACK SelectionBubble::mouse_hook(int code, WPARAM event, LPARAM data) {
    if (code == HC_ACTION && listener_ && (event == WM_LBUTTONDOWN || event == WM_LBUTTONUP ||
                                           event == WM_RBUTTONDOWN || event == WM_MOUSEWHEEL)) {
        const auto point = reinterpret_cast<const MSLLHOOKSTRUCT*>(data)->pt;
        const auto bits = uint64_t(static_cast<uint32_t>(point.x)) | (uint64_t(static_cast<uint32_t>(point.y)) << 32);
        PostMessageW(listener_->host_, selection_bubble_pointer, event, std::bit_cast<LPARAM>(bits));
    }
    return CallNextHookEx(nullptr, code, event, data);
}

void CALLBACK SelectionBubble::foreground_hook(HWINEVENTHOOK hook, DWORD, HWND window, LONG, LONG, DWORD, DWORD) {
    if (listener_ && listener_->foreground_ == hook && listener_->source_ && listener_->source_ != window &&
        !listener_->menu_open_ && GetForegroundWindow() != listener_->source_) listener_->dismiss();
}

void SelectionBubble::pointer(WPARAM event, LPARAM coordinates, bool suppressed) {
    if (!mouse_ || menu_open_) return;
    const auto position = position_from(coordinates);
    const auto root = GetAncestor(WindowFromPoint(position), GA_ROOT);
    if (owns(root)) return;
    if (suppressed || event == WM_RBUTTONDOWN || event == WM_MOUSEWHEEL) {
        dismiss();
        down_.reset();
        click_.reset();
        return;
    }
    if (event == WM_LBUTTONDOWN) {
        dismiss();
        down_.reset();
        RECT bounds{};
        if (root && GetWindowRect(root, &bounds)) down_ = Gesture{root, position, bounds, GetTickCount64()};
        return;
    }
    const auto down = std::exchange(down_, std::nullopt);
    RECT bounds{};
    if (!down || down->window != root || !focus_for(root) || !GetWindowRect(root, &bounds) || !EqualRect(&bounds, &down->bounds)) {
        click_.reset();
        return;
    }
    const auto dpi = monitor_dpi({position.x, position.y});
    const auto distance = std::max(std::abs(position.x - down->position.x), std::abs(position.y - down->position.y));
    const auto prior = std::exchange(click_, std::nullopt);
    const bool drag = distance >= dip(6, dpi);
    const bool double_click = !drag && prior && prior->window == root && down->time - prior->time <= GetDoubleClickTime() &&
        std::abs(position.x - prior->position.x) <= GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi) &&
        std::abs(position.y - prior->position.y) <= GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi);
    if (!drag && !double_click) {
        click_ = *down;
        return;
    }
    queued_ = Gesture{root, position, bounds, down->time};
    if (!SetTimer(host_, selection_bubble_probe_timer, 65, nullptr)) queued_.reset();
}

void SelectionBubble::probe(bool suppressed) {
    KillTimer(host_, selection_bubble_probe_timer);
    const auto gesture = std::exchange(queued_, std::nullopt);
    if (!gesture || !mouse_ || suppressed || worker_.joinable()) return;
    const auto focus = focus_for(gesture->window);
    if (!focus) return;
    source_ = gesture->window;
    focus_ = focus;
    anchor_ = {gesture->position.x, gesture->position.y};
    const int radius = dip(16, monitor_dpi(anchor_));
    const RECT required_area{anchor_.x - radius, anchor_.y - radius, anchor_.x + radius, anchor_.y + radius};
    disregard_result_ = false;
    worker_ = std::jthread([this, host = host_, source = source_, required_area](std::stop_token stop) {
        try {
            if (!stop.stop_requested()) result_ = selected_text(source, &required_area);
        } catch (...) {}
        PostMessageW(host, selection_bubble_ready, 0, 0);
    });
}

void SelectionBubble::finish(bool suppressed, const Preferences& prefs) {
    if (!worker_.joinable()) return;
    worker_.join();
    auto text = std::exchange(result_, {});
    if (disregard_result_) return;
    if (!mouse_ || suppressed || !has_letter(text) || focus_for(source_) != focus_) {
        dismiss();
        return;
    }
    pending_ = std::move(text);
    show(prefs);
}

std::optional<SelectionBubble::Source> SelectionBubble::take() {
    std::optional<Source> value;
    if (window_ && !pending_.empty() && focus_for(source_) == focus_)
        value = Source{source_, anchor_, std::move(pending_)};
    dismiss();
    return value;
}

void SelectionBubble::dismiss() {
    if (host_) KillTimer(host_, selection_bubble_probe_timer);
    queued_.reset();
    disregard_result_ = true;
    worker_.request_stop();
    if (window_) DestroyWindow(window_);
    renderer_.Reset();
    graphics_ = {};
    std::wstring{}.swap(pending_);
    source_ = focus_ = nullptr;
}

void SelectionBubble::show(const Preferences& prefs) {
    chinese_ = prefs.chinese();
    appearance_ = prefs.appearance;
    const auto dpi = monitor_dpi(anchor_);
    const auto frame = selection_bubble_frame(anchor_, work_area(anchor_), dpi);
    if (frame.empty() || !graphics_.open()) { dismiss(); return; }
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = dispatch;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = bubble_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { dismiss(); return; }
    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, type.lpszClassName, L"WSnip",
                         WS_POPUP | WS_CLIPCHILDREN, frame.left, frame.top, frame.width(), frame.height(),
                         host_, nullptr, instance, this)) {
        dismiss();
        return;
    }
    if (!apply_round_region(window_, frame.width())) {
        dismiss();
        return;
    }
    const auto translate = CreateWindowW(L"BUTTON", prefs.label(L"翻译选中文字", L"Translate selected text"),
        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, frame.width(), frame.height(), window_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(Translate)), instance, nullptr);
    if (!translate || !SetWindowSubclass(translate, button_message, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !schedule_hide(initial_timeout)) { dismiss(); return; }
    tooltip_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        window_, nullptr, instance, nullptr);
    if (tooltip_) {
        TOOLINFOW tip{};
        tip.cbSize = sizeof(tip);
        tip.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tip.hwnd = window_;
        tip.uId = reinterpret_cast<UINT_PTR>(translate);
        tip.lpszText = const_cast<wchar_t*>(prefs.label(L"翻译选中文字（右键可关闭悬浮译标）",
            L"Translate selected text (right-click to disable this button)"));
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, dip(280, dpi));
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
        set_excluded_from_capture(tooltip_);
    }
    set_excluded_from_capture(window_);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
}

bool SelectionBubble::schedule_hide(UINT delay) {
    hide_deadline_ = GetTickCount64() + delay;
    return SetTimer(window_, hide_timer, delay, nullptr) != 0;
}

void SelectionBubble::draw_badge(const DRAWITEMSTRUCT& button) {
    if (!renderer_) {
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&props, &renderer_))) return;
    }
    if (FAILED(renderer_->BindDC(button.hDC, &button.rcItem))) return;
    const auto palette = Palette::load(appearance_);
    const bool contrast = high_contrast();
    const bool pressed = (button.itemState & ODS_SELECTED) != 0;
    const bool active = pressed || hovered_;
    const bool focused = (button.itemState & ODS_FOCUS) != 0;
    const auto edge = focused || (active && !contrast) ? palette.blue : palette.edge;
    auto fill = palette.panel;
    auto ink = contrast ? palette.ink : palette.blue;
    if (active && contrast) {
        fill = palette.blue_fill;
        ink = palette.on_blue;
    } else if (active) {
        fill = pressed ? palette.selected : palette.hover;
    }
    const int size = button.rcItem.right - button.rcItem.left;
    const Point center{size / 2, size / 2};
    Painter pen(*renderer_.Get(), graphics_);
    renderer_->BeginDraw();
    renderer_->Clear(edge);
    const float scale = size / 24.0f;
    const float radius = std::max(0.5f, size / 2.0f - (focused ? 2.0f : 1.0f) * scale);
    renderer_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(size / 2.0f, size / 2.0f), radius, radius), pen.brush(fill));
    draw_tool_icon(pen, Item::Translate, center, MulDiv(size, 96, 24), ink);
    if (FAILED(renderer_->EndDraw())) renderer_.Reset();
}

void SelectionBubble::menu(POINT point) {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, Translate, chinese_ ? L"立即翻译" : L"Translate now");
    AppendMenuW(menu, MF_STRING, Settings, chinese_ ? L"划词翻译设置…" : L"Selection translation settings…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, Disable, chinese_ ? L"关闭悬浮译标" : L"Disable selection button");
    const auto window = window_;
    menu_open_ = true;
    KillTimer(window, hide_timer);
    if (tooltip_) SendMessageW(tooltip_, TTM_POP, 0, 0);
    SetForegroundWindow(window);
    const auto choice = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, point.x, point.y, window, nullptr);
    DestroyMenu(menu);
    if (owns(window) && GetForegroundWindow() == window && choice != Settings) SetForegroundWindow(source_);
    menu_open_ = false;
    if (!owns(window)) return;
    if (choice == Translate && focus_for(source_) != focus_) {
        // The source thread may restore its focused control after foreground activation.
        if (!SetTimer(window, translate_after_focus_timer, 85, nullptr)) dismiss();
        return;
    }
    if (choice) PostMessageW(host_, selection_bubble_action, choice, reinterpret_cast<LPARAM>(window));
    else if (!hovered_ && !schedule_hide(menu_timeout)) dismiss();
}

LRESULT CALLBACK SelectionBubble::button_message(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    auto& bubble = *reinterpret_cast<SelectionBubble*>(ref);
    switch (message) {
    case WM_MOUSEMOVE: {
        if (bubble.hovered_) break;
        const auto cursor = screen_cursor();
        if (bubble.owns(GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT))) {
            TRACKMOUSEEVENT event{sizeof(event), TME_LEAVE, window, 0};
            if (TrackMouseEvent(&event)) {
                bubble.hovered_ = true;
                KillTimer(bubble.window_, hide_timer);
                InvalidateRect(window, nullptr, FALSE);
            }
        }
        break;
    }
    case WM_MOUSELEAVE:
        if (bubble.hovered_) {
            bubble.hovered_ = false;
            InvalidateRect(window, nullptr, FALSE);
            if (!bubble.menu_open_ && !bubble.schedule_hide(leave_timeout)) {
                bubble.dismiss();
                return 0;
            }
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(window, button_message, id);
        break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK SelectionBubble::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<SelectionBubble*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<SelectionBubble*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DRAWITEM:
        if (wp != Translate || !lp) break;
        try { self->draw_badge(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); }
        catch (...) { self->renderer_.Reset(); }
        return TRUE;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        if (const auto button = GetDlgItem(window, Translate)) InvalidateRect(button, nullptr, FALSE);
        break;
    case WM_DPICHANGED: {
        const auto button = GetDlgItem(window, Translate);
        if (!button) break;
        const int dpi = HIWORD(wp);
        const auto frame = selection_bubble_frame(self->anchor_, work_area(self->anchor_), dpi);
        if (frame.empty() || !SetWindowPos(window, nullptr, frame.left, frame.top, frame.width(), frame.height(),
                SWP_NOACTIVATE | SWP_NOZORDER) || !MoveWindow(button, 0, 0, frame.width(), frame.height(), TRUE) ||
                !apply_round_region(window, frame.width())) {
            self->dismiss();
        } else if (self->tooltip_) {
            SendMessageW(self->tooltip_, TTM_SETMAXTIPWIDTH, 0, dip(280, dpi));
        }
        return 0;
    }
    case WM_DISPLAYCHANGE:
        self->dismiss();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == Translate && HIWORD(wp) == BN_CLICKED)
            PostMessageW(self->host_, selection_bubble_action, Translate, reinterpret_cast<LPARAM>(window));
        return 0;
    case WM_CONTEXTMENU: {
        POINT point{};
        if (GetCursorPos(&point)) self->menu(point);
        return 0;
    }
    case WM_TIMER:
        if (wp == translate_after_focus_timer) {
            KillTimer(window, translate_after_focus_timer);
            PostMessageW(self->host_, selection_bubble_action, Translate, reinterpret_cast<LPARAM>(window));
            return 0;
        }
        if (wp == hide_timer) {
            if (!self->hovered_ && !self->menu_open_ && GetTickCount64() >= self->hide_deadline_) self->dismiss();
            return 0;
        }
        break;
    case WM_NCDESTROY:
        self->window_ = self->tooltip_ = nullptr;
        self->hovered_ = false;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
