#include "win/selection_bubble.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/translation_selection.hpp"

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
    RECT bubble{};
    if (window_ && GetWindowRect(window_, &bubble) && PtInRect(&bubble, position)) return;
    if (suppressed || event == WM_RBUTTONDOWN || event == WM_MOUSEWHEEL) {
        dismiss();
        down_.reset();
        click_.reset();
        return;
    }
    const auto root = GetAncestor(WindowFromPoint(position), GA_ROOT);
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
    if (font_) DeleteObject(std::exchange(font_, nullptr));
    std::wstring{}.swap(pending_);
    source_ = focus_ = nullptr;
}

void SelectionBubble::show(const Preferences& prefs) {
    chinese_ = prefs.chinese();
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = dispatch;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    type.lpszClassName = bubble_class;
    if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { dismiss(); return; }
    const auto area = work_area(anchor_);
    const auto dpi = monitor_dpi(anchor_);
    const int width = std::min(dip(chinese_ ? 54 : 90, dpi), area.width());
    const int height = std::min(dip(32, dpi), area.height());
    if (width <= 0 || height <= 0) { dismiss(); return; }
    const int left = std::clamp(anchor_.x + dip(9, dpi), area.left, area.right - width);
    const int below = anchor_.y + dip(16, dpi);
    const int top = std::clamp(below + height <= area.bottom ? below : anchor_.y - height - dip(6, dpi), area.top, area.bottom - height);
    if (!CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, type.lpszClassName, L"WSnip",
                         WS_POPUP, left, top, width, height, host_, nullptr, instance, this)) {
        dismiss();
        return;
    }
    const auto translate = CreateWindowW(L"BUTTON", chinese_ ? L"翻译" : L"Translate", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        0, 0, width, height, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(Translate)), instance, nullptr);
    if (!translate || !SetTimer(window_, hide_timer, 4500, nullptr)) { dismiss(); return; }
    font_ = CreateFontW(-dip(14, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (font_) SendMessageW(translate, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    set_excluded_from_capture(window_);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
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
    else if (!SetTimer(window, hide_timer, 1500, nullptr)) dismiss();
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
            POINT cursor{};
            RECT bounds{};
            const bool hover = GetCursorPos(&cursor) && GetWindowRect(window, &bounds) && PtInRect(&bounds, cursor);
            if (!hover || !SetTimer(window, hide_timer, 1000, nullptr)) self->dismiss();
            return 0;
        }
        break;
    case WM_NCDESTROY:
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wp, lp);
}

} // namespace wsnip::win
