#include "win/shelf_edge.hpp"

#include "win/screen.hpp"

namespace wsnip::win {
namespace {
constexpr UINT open_delay = 550;
constexpr UINT fast_open_delay = 80;
constexpr UINT close_delay = 500;

bool fast_open_active() {
    return GetAsyncKeyState(VK_MENU) < 0 || GetAsyncKeyState(VK_LBUTTON) < 0;
}

BOOL CALLBACK collect_bands(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        const auto bounds = rect(info.rcMonitor);
        const auto area = shelf_edge_band({info.rcWork.left, bounds.top, info.rcWork.right, bounds.bottom},
                                          monitor_dpi({bounds.left, bounds.top}));
        if (!area.empty()) reinterpret_cast<std::vector<Rect>*>(data)->push_back(area);
    }
    return TRUE;
}

bool pressed_button() {
    return GetAsyncKeyState(VK_LBUTTON) < 0 || GetAsyncKeyState(VK_RBUTTON) < 0 || GetAsyncKeyState(VK_MBUTTON) < 0;
}
} // namespace

Rect shelf_edge_band(Rect monitor, int dpi) {
    if (monitor.empty()) return {};
    const auto scale = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
    const auto desired = std::max(scale(480), monitor.width() * 44 / 100);
    const auto width = std::min({monitor.width(), scale(shelf_width_dip), desired});
    const auto left = monitor.left + (monitor.width() - width) / 2;
    return {left, monitor.top, left + width, std::min(monitor.bottom, monitor.top + std::max(1, scale(2)))};
}

ShelfEdge* ShelfEdge::watcher_ = nullptr;

ShelfEdge::~ShelfEdge() { enable(nullptr, false); }

bool ShelfEdge::enable(HWND host, bool enabled) {
    if (hook_ && enabled && host == host_) return true;
    cancel_timer();
    if (hook_) UnhookWindowsHookEx(hook_);
    if (watcher_ == this) watcher_ = nullptr;
    hook_ = nullptr;
    host_ = nullptr;
    bands_.clear();
    panel_ = nullptr;
    safe_ = {};
    pointer_ = {};
    posted_ = wait_to_leave_ = false;
    if (!enabled) return true;
    if (!host || watcher_) return false;
    host_ = host;
    display_changed();
    hook_ = SetWindowsHookExW(WH_MOUSE_LL, mouse_hook, GetModuleHandleW(nullptr), 0);
    if (!hook_) { host_ = nullptr; bands_.clear(); return false; }
    watcher_ = this;
    return true;
}

void ShelfEdge::display_changed() {
    if (!host_) return;
    cancel_timer();
    bands_.clear();
    EnumDisplayMonitors(nullptr, nullptr, collect_bands, reinterpret_cast<LPARAM>(&bands_));
    watch_panel(panel_);
}

void ShelfEdge::watch_panel(HWND panel) {
    cancel_timer();
    panel_ = panel;
    safe_ = {};
    RECT bounds{};
    if (panel && GetWindowRect(panel, &bounds)) {
        const auto margin = MulDiv(16, GetDpiForWindow(panel), 96);
        safe_ = rect(bounds).inflated(margin);
        safe_.top = std::min(safe_.top, monitor_bounds({bounds.left, bounds.top}).top);
    }
    pointer_ = locate(screen_cursor());
    if (panel_ && !pointer_.near_panel) schedule(Action::Close);
}

void ShelfEdge::panel_closed() {
    if (!hook_) return;
    watch_panel(nullptr);
    wait_to_leave_ = pointer_.edge != 0;
}

ShelfEdge::Location ShelfEdge::locate(Point point) const {
    if (panel_) return {0, safe_.contains(point)};
    for (size_t i = 0; i < bands_.size(); ++i)
        if (bands_[i].contains(point)) return {i + 1, false};
    return {};
}

void ShelfEdge::sample(Point point, bool button_released) {
    const auto location = locate(point);
    if (location == pointer_ && !button_released) return;
    if (!panel_ && !location.edge) wait_to_leave_ = false;
    if (location.edge && location.edge != pointer_.edge) edge_entered_ = GetTickCount64();
    pointer_ = location;
    if (!posted_) posted_ = PostMessageW(host_, shelf_edge_pointer, 0, 0) != FALSE;
}

LRESULT CALLBACK ShelfEdge::mouse_hook(int code, WPARAM event, LPARAM data) {
    if (code == HC_ACTION && watcher_) {
        const bool released = event == WM_LBUTTONUP || event == WM_RBUTTONUP || event == WM_MBUTTONUP;
        if (event == WM_MOUSEMOVE || (released && watcher_->panel_))
            watcher_->sample(point(reinterpret_cast<const MSLLHOOKSTRUCT*>(data)->pt), released);
    }
    return CallNextHookEx(nullptr, code, event, data);
}

void ShelfEdge::cancel_timer() {
    if (host_) KillTimer(host_, shelf_edge_timer);
    pending_ = Action::None;
    armed_edge_ = 0;
    due_ = 0;
}

void ShelfEdge::schedule(Action action) {
    if (!host_ || action == Action::None) return;
    const auto delay = action == Action::Open ? (fast_open_active() ? fast_open_delay : open_delay) : close_delay;
    if (SetTimer(host_, shelf_edge_timer, delay, nullptr)) {
        pending_ = action;
        armed_edge_ = pointer_.edge;
        due_ = GetTickCount64() + delay;
    }
}

void ShelfEdge::pointer_changed(bool can_open) {
    posted_ = false;
    if (!hook_) return;
    const UINT target_delay = fast_open_active() ? fast_open_delay : open_delay;
    if (panel_) {
        if (pointer_.near_panel) cancel_timer();
        else if (pending_ != Action::Close) schedule(Action::Close);
    } else if (!pointer_.edge || wait_to_leave_ || !can_open) {
        cancel_timer();
    } else if (pending_ != Action::Open || armed_edge_ != pointer_.edge || edge_entered_ + target_delay > due_ ||
               (fast_open_active() && due_ > GetTickCount64() + fast_open_delay + 20)) {
        schedule(Action::Open);
    }
}

ShelfEdge::Action ShelfEdge::timer(bool can_open) {
    if (!hook_ || pending_ == Action::None || GetTickCount64() < due_) return Action::None;
    const auto action = pending_;
    const auto matching = armed_edge_;
    cancel_timer();
    pointer_ = locate(screen_cursor());
    if (action == Action::Open) {
        if (can_open && !panel_ && !wait_to_leave_ && pointer_.edge == matching) return Action::Open;
    } else if (panel_ && !pointer_.near_panel && !pressed_button()) return Action::Close;
    return Action::None;
}

void ShelfEdge::defer_close() { if (panel_ && !pointer_.near_panel) schedule(Action::Close); }

} // namespace wsnip::win
