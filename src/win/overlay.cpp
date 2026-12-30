#include "win/overlay.hpp"
#include "core/annotation_curve.hpp"
#include "win/msaa_properties.hpp"
#include "core/recording.hpp"
#include "win/long_shot_layout.hpp"
#include "win/recording_session.hpp"
#include "win/messages.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <windowsx.h>
#include <cmath>
#include <cwchar>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Selection";
constexpr UINT finish_text = WM_APP + 20;

bool down(int key) { return (GetKeyState(key) & 0x8000) != 0; }
bool freehand(Tool tool) { return tool == Tool::Pen || tool == Tool::Highlight; }

std::optional<Item> drawing_shortcut(UINT key, std::optional<CanvasAction> action, bool shift, bool capture) {
    constexpr Item digits[]{Item::Rectangle, Item::Ellipse, Item::Arrow, Item::Line, Item::Pen,
                            Item::Highlight, Item::Text, Item::Number, Item::Spotlight};
    if (key >= '1' && key <= '9') return digits[key - '1'];
    if (!action) return {};
    switch (*action) {
    case CanvasAction::Rectangle:
        if (capture) return shift ? Item::Ellipse : Item::Rectangle;
        return {};
    case CanvasAction::Arrow: return Item::Arrow;
    case CanvasAction::Pen: return shift && capture ? Item::Highlight : Item::Pen;
    case CanvasAction::Text: return Item::Text;
    case CanvasAction::Number: return Item::Number;
    case CanvasAction::Mosaic: return shift && capture ? Item::Blur : Item::Mosaic;
    case CanvasAction::Blur: return Item::Blur;
    default: return {};
    }
}

HCURSOR resize_cursor(Handle handle) {
    switch (handle) {
    case Handle::NW: case Handle::SE: return LoadCursorW(nullptr, IDC_SIZENWSE);
    case Handle::NE: case Handle::SW: return LoadCursorW(nullptr, IDC_SIZENESW);
    case Handle::W: case Handle::E: return LoadCursorW(nullptr, IDC_SIZEWE);
    case Handle::N: case Handle::S: return LoadCursorW(nullptr, IDC_SIZENS);
    default: return LoadCursorW(nullptr, IDC_CROSS);
    }
}

Point scale_point(Point p, Rect from, Rect to) {
    return {to.left + MulDiv(p.x - from.left, to.width(), from.width()),
            to.top + MulDiv(p.y - from.top, to.height(), from.height())};
}

Mark scale_mark(Mark mark, Rect area) {
    const Rect original = mark.bounds();
    if (mark.tool == Tool::Text) {
        const float ratio = original.height() > 0 ? static_cast<float>(area.height()) / static_cast<float>(original.height()) : 1.0f;
        mark.size = std::clamp(mark.size * ratio, 8.0f, 120.0f);
        mark.from = mark.to = {area.left, area.top};
        mark.measured_text = {};
        return mark;
    }
    mark.from = scale_point(mark.from, original, area);
    mark.to = scale_point(mark.to, original, area);
    for (auto& p : mark.path) p = scale_point(p, original, area);
    for (auto& a : mark.anchors) a = scale_point(a, original, area);
    return mark;
}

Point constrain_square(Point origin, Point target, Rect bounds) {
    const int dx = target.x - origin.x;
    const int dy = target.y - origin.y;
    const int sx = dx < 0 ? -1 : 1;
    const int sy = dy < 0 ? -1 : 1;
    const int max_x = sx > 0 ? std::max(0, bounds.right - origin.x) : std::max(0, origin.x - bounds.left);
    const int max_y = sy > 0 ? std::max(0, bounds.bottom - origin.y) : std::max(0, origin.y - bounds.top);
    const int side = std::min({std::max(std::abs(dx), std::abs(dy)), max_x, max_y});
    return {origin.x + sx * side, origin.y + sy * side};
}

bool is_mask_tool(Tool tool) {
    return mask_tool(tool) || tool == Tool::Spotlight;
}

void shade_outside(Painter& pen, Rect full, Rect selection, D2D1_COLOR_F shade) {
    if (selection.empty()) { pen.fill(full, shade); return; }
    pen.fill({full.left, full.top, full.right, selection.top}, shade);
    pen.fill({full.left, selection.bottom, full.right, full.bottom}, shade);
    pen.fill({full.left, selection.top, selection.left, selection.bottom}, shade);
    pen.fill({selection.right, selection.top, full.right, selection.bottom}, shade);
}

Overlay* active_copy_guard_overlay{};
} // namespace

LRESULT CALLBACK Overlay::copy_guard_keyboard_hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && active_copy_guard_overlay && lp &&
        (wp == WM_KEYDOWN || wp == WM_KEYUP || wp == WM_SYSKEYDOWN || wp == WM_SYSKEYUP)) {
        const auto& kb = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        const bool is_down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        const bool injected = (kb.flags & LLKHF_INJECTED) != 0;
        const ULONGLONG now = GetTickCount64();
        auto& self = *active_copy_guard_overlay;
        if (kb.vkCode == VK_CONTROL || kb.vkCode == VK_LCONTROL || kb.vkCode == VK_RCONTROL) {
            self.copy_guard_.on_ctrl_change(is_down, !injected, now);
        } else if (is_down && kb.vkCode == 'C') {
            self.last_c_injected_ = injected;
            self.last_c_event_ms_ = now;
        } else if (is_down && !injected) {
            self.copy_guard_.on_non_ctrl_key(down(VK_CONTROL));
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void Overlay::install_copy_guard() {
    if (copy_guard_hook_ || active_copy_guard_overlay) return;
    copy_guard_.reset();
    last_c_injected_ = false;
    last_c_event_ms_ = 0;
    copy_guard_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, copy_guard_keyboard_hook, GetModuleHandleW(nullptr), 0);
    if (copy_guard_hook_) active_copy_guard_overlay = this;
}

void Overlay::remove_copy_guard() {
    if (copy_guard_hook_) {
        UnhookWindowsHookEx(std::exchange(copy_guard_hook_, nullptr));
    }
    if (active_copy_guard_overlay == this) active_copy_guard_overlay = nullptr;
}

Overlay::Overlay(HWND host, Rect screen, std::vector<WindowCandidate> windows,
                 Preferences& preferences, bool pin_on_enter, std::optional<Output> start_action)
    : host_(host), screen_(screen), prefs_(preferences), start_action_(start_action), windows_(std::move(windows)),
      palette_(Palette::load(preferences.appearance)), snap_mode_(preferences.auto_snap_mode),
      remembered_snap_mode_(preferences.auto_snap_mode == AutoSnapMode::Off ? AutoSnapMode::WindowsAndControls : preferences.auto_snap_mode),
      snap_layer_(preferences.auto_snap_mode == AutoSnapMode::WindowsOnly ? SnapLayer::Window : SnapLayer::Control) {
    tools_.pin_on_enter = pin_on_enter;
    if (regular_capture()) radius_percent_ = preferences.capture_radius_percent;
    for (auto& candidate : windows_) {
        candidate.bounds = local(candidate.bounds);
        for (auto& control : candidate.controls) control.bounds = local(control.bounds);
    }
}

Overlay::Overlay(HWND host, Preferences& preferences, AnnotationCanvas canvas)
    : host_(host), screen_(canvas.base->bounds()), frozen_(std::move(canvas.base)), prefs_(preferences),
      editing_pin_(true), palette_(Palette::load(preferences.appearance)), document_(std::move(canvas.document)),
      radius_(canvas.radius), active_watermark_(std::move(canvas.watermark)) {
    tools_.watermark = !active_watermark_.empty();
}

Overlay::~Overlay() {
    ended_ = true;
    viewport_worker_.request_stop();
    if (viewport_worker_.joinable()) viewport_worker_.join();
    reset_snap();
    window_worker_.request_stop();
    if (window_worker_.joinable()) window_worker_.join();
    clear_barcode_scan();
    redaction_worker_.request_stop();
    if (redaction_worker_.joinable()) redaction_worker_.join();
    translation_worker_.request_stop();
    if (translation_worker_.joinable()) translation_worker_.join();
    remove_copy_guard();
    if (hwnd_) {
        if (accessibility_) {
            constexpr std::array properties{msaa::name, msaa::description};
            accessibility_->ClearHwndProps(hwnd_, msaa::client_id, CHILDID_SELF, properties.data(), static_cast<int>(properties.size()));
        }
        DestroyWindow(hwnd_);
    }
    if (editor_font_) DeleteObject(editor_font_);
    if (editor_bg_brush_) DeleteObject(editor_bg_brush_);
}

Overlay::CaptureResult Overlay::open_capture() {
    if (screen_.empty() || static_cast<uint64_t>(screen_.width()) * screen_.height() > Image::max_pixels)
        return CaptureResult::NoImage;

    // Prepare a hidden Direct2D target on the UI thread while GDI reads the
    // desktop on its own DCs. Even a failed window creation joins the reader.
    Image image;
    const auto read = [&image, screen = screen_]() noexcept {
        try { image = capture_screen(screen); }
        catch (...) { image = {}; } // Report NoImage through the normal capture failure path.
    };
    std::jthread reader;
    try {
        reader = std::jthread([read] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            read();
        });
    } catch (...) {
        read(); // No worker available. Keep the same single HDR deadline.
    }
    const auto frame = create_window({});
    if (frame.empty() || !surface_.open(graphics_, hwnd_, {}, false)) return CaptureResult::WindowFailed;
    if (reader.joinable()) reader.join();
    if (image.empty()) return CaptureResult::NoImage;
    frozen_ = std::make_shared<const Image>(std::move(image));
    surface_.bitmap = make_bitmap(*surface_.target.Get(), *frozen_);
    if (!surface_.bitmap) {
        surface_.reset();
        if (!surface_.open(graphics_, hwnd_, *frozen_)) return CaptureResult::WindowFailed;
    }
    present(frame, {});
    return CaptureResult::Ready;
}

bool Overlay::open(Rect initial, InlineEditor inline_editor) {
    if (!frozen_ || frozen_->empty()) return false;
    const auto frame = create_window(inline_editor);
    if (frame.empty()) return false;
    // A hidden host cannot present yet. The first WM_PAINT creates the target at its actual size.
    if ((!inline_editor || IsWindowVisible(inline_editor.parent)) &&
        !surface_.open(graphics_, hwnd_, *frozen_, !scaled_canvas())) return false;
    present(frame, initial);
    return true;
}

Rect Overlay::create_window(InlineEditor inline_editor) {
    if (!graphics_.open()) return {};
    embedded_ = inline_editor;
    const auto parent = inline_editor.parent;
    if (embedded_) {
        const Point size{frozen_->width(), frozen_->height()};
        if (std::max(size.x, size.y) > 2048) {
            const auto fit = aspect_fit_rect({0, 0, 2048, 2048}, size);
            proxy_ = scale_recording_frame(*frozen_, {fit.width(), fit.height()});
        }
        snap_mode_ = AutoSnapMode::Off;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = dispatch;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = window_class;
    RegisterClassExW(&wc);
    RECT client{};
    if (parent) GetClientRect(parent, &client);
    const Rect frame = parent ? rect(client) : scrollable() ? viewport_frame_ : screen_;
    const auto title = cropping_pin_ ? prefs_.label(L"WSnip 贴图裁剪", L"WSnip pin crop")
        : scrollable() ? prefs_.label(L"WSnip 贴图标注", L"WSnip pin annotation")
        : parent ? prefs_.label(L"拼图标注", L"Collage annotation")
                 : prefs_.label(L"WSnip 截图选区", L"WSnip screenshot selection");
    const DWORD style = scrollable() ? WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME |
                                       (vertical_viewport() ? WS_VSCROLL : WS_HSCROLL)
        : parent ? WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP : WS_POPUP;
    hwnd_ = CreateWindowExW(parent ? 0 : WS_EX_TOPMOST | WS_EX_TOOLWINDOW, window_class, title, style,
                            frame.left, frame.top, frame.width(), frame.height(), parent, nullptr, wc.hInstance, this);
    return hwnd_ ? frame : Rect{};
}

void Overlay::present(Rect frame, Rect initial) {
    const auto parent = embedded_.parent;
    const auto& defaults = prefs_.annotations;
    tools_.select_tool(defaults.shape);
    tools_.select_tool(defaults.brush);
    tools_.select_tool(defaults.mask);
    const auto initial_tool = defaults.last_tool != Tool::Select ? defaults.last_tool
                              : embedded_ ? Tool::Arrow : Tool::Rectangle;
    tools_.select_tool(editing_pin_ && !cropping_pin_ ? initial_tool : Tool::Select);
    select_mark({});
    if (scrollable()) style_viewport_title();
    // The canvas handles shortcuts. The annotation edit control uses the
    // default input context for composition when it is opened.
    ImmAssociateContextEx(hwnd_, nullptr, 0);
    if (!embedded_) set_excluded_from_capture(hwnd_);
    if (SUCCEEDED(msaa::create(accessibility_.GetAddressOf()))) {
        set_redaction_status({});
        announce_focus();
    }
    selection_ = intersect(frozen_->bounds(), local(initial));
    activate_capture_tool();
    refresh_layout();
    const auto mouse = image_point(client_cursor(hwnd_));
    pointer_on_canvas_ = frozen_->bounds().contains(mouse);
    cursor_ = {std::clamp(mouse.x, 0, frozen_->width() - 1), std::clamp(mouse.y, 0, frozen_->height() - 1)};
    if (selection_.empty()) update_snap(cursor_);
    install_copy_guard();
    refresh_inspection();
    announce_description();
    SetWindowPos(hwnd_, parent ? HWND_TOP : HWND_TOPMOST, frame.left, frame.top, frame.width(), frame.height(), SWP_SHOWWINDOW);
    if (!embedded_) SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    UpdateWindow(hwnd_);
    schedule_barcode_scan();
}

LRESULT CALLBACK Overlay::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto instance = static_cast<Overlay*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        instance->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
    }
    auto* view = reinterpret_cast<Overlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!view) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        view->ended_ = true;
        view->reset_snap();
        view->clear_barcode_scan();
        view->redaction_worker_.request_stop();
        if (view->redaction_worker_.joinable()) view->redaction_worker_.join();
        view->translation_worker_.request_stop();
        if (view->translation_worker_.joinable()) view->translation_worker_.join();
        view->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    // Creation messages can be delivered while the desktop is still being read.
    if (!view->frozen_) return DefWindowProcW(hwnd, msg, wp, lp);
    try {
        return view->message(msg, wp, lp);
    } catch (...) {
        view->finish({});
        return msg == WM_NCCREATE ? FALSE : 0;
    }
}

LRESULT Overlay::message(UINT msg, WPARAM wp, LPARAM lp) {
    if (window_worker_.joinable()) {
        switch (msg) {
        case WM_KEYDOWN: if (wp == VK_ESCAPE) cancel_isolated_window(); return 0;
        case WM_RBUTTONUP: cancel_isolated_window(); return 0;
        case WM_SYSKEYDOWN: case WM_MOUSEMOVE: case WM_MOUSEWHEEL:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: return 0;
        default: break;
        }
    }
    if (viewport_worker_.joinable()) {
        switch (msg) {
        case WM_KEYDOWN: if (wp == VK_ESCAPE) finish({}); return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: return 0;
        default: break;
        }
    }
    // Use the mouse message that triggered each edit. A busy capture or
    // preview can dequeue a complete stroke after the pointer has moved.
    const auto mouse_position = [this, lp] {
        // Client coordinates in mouse messages are signed 16-bit values.
        if (screen_.width() > MAXSHORT || screen_.height() > MAXSHORT) return client_cursor(hwnd_);
        return Point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    };
    switch (msg) {
    case redaction_done: complete_redaction(); return 0;
    case translation_done: complete_translation(wp); return 0;
    case translation_progress: receive_translation_progress(wp); return 0;
    case control_probe_done: complete_control_probe(wp); return 0;
    case isolated_window_done: complete_isolated_window(); return 0;
    case viewport_render_done: complete_viewport_render(); return 0;
    case WM_TIMER:
        if (wp == window_status_timer) {
            if (!window_worker_.joinable()) set_window_status({});
            return 0;
        }
        if (wp == control_dwell_timer) { start_control_probe(); return 0; }
        if (wp == snap_glide_timer) { advance_snap_glide(); return 0; }
        if (wp == visual_snap_timer) {
            const bool pending = snap_timer_pending_;
            stop_snap_timer();
            if (pending && !ended_ && drag_ == Drag::None) update_snap(cursor_, true);
            return 0;
        }
        if (wp == barcode_scan_timer) { advance_barcode_scan(); return 0; }
        if (wp == redaction_status_timer) {
            if (!tools_.redacting) set_redaction_status({});
            return 0;
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case WM_SETTINGCHANGE:
        palette_ = Palette::load(prefs_.appearance);
        if (scrollable()) style_viewport_title();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_DPICHANGED:
        if (scrollable() && lp) {
            const auto bounds = rect(*reinterpret_cast<const RECT*>(lp));
            SetWindowPos(hwnd_, nullptr, bounds.left, bounds.top, bounds.width(), bounds.height(), SWP_NOZORDER | SWP_NOACTIVATE);
            refresh_layout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_GETMINMAXINFO:
        if (scrollable()) {
            const auto scale = static_cast<int>(GetDpiForWindow(hwnd_));
            const auto area = work_area(handle_point(viewport_frame_, Handle::None));
            auto& limits = *reinterpret_cast<MINMAXINFO*>(lp);
            limits.ptMinTrackSize = {std::min(dip(500, scale), area.width()), std::min(dip(290, scale), area.height())};
            return 0;
        }
        break;
    case WM_SIZE:
        if (scaled_canvas()) {
            cancel_drag();
            end_text(true);
            refresh_layout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (wp & MK_LBUTTON) copy_guard_.on_mouse_drag(GetTickCount64(), down(VK_CONTROL));
        if (regular_capture() || polyline_.active()) {
            pointer_on_canvas_ = true;
            if (!tracking_pointer_) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd_, 0};
                tracking_pointer_ = TrackMouseEvent(&tracking) != FALSE;
            }
        }
        move(mouse_position());
        refresh_inspection();
        return 0;
    case WM_MOUSELEAVE:
        tracking_pointer_ = pointer_on_canvas_ = false;
        if (polyline_.active()) update_polyline();
        refresh_inspection();
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        copy_guard_.on_mouse_down(msg == WM_LBUTTONDBLCLK, down(VK_CONTROL));
        color_shift_pressed_.reset();
        press(mouse_position(), msg == WM_LBUTTONDBLCLK);
        refresh_inspection();
        return 0;
    case WM_LBUTTONUP:
        copy_guard_.on_mouse_up(GetTickCount64(), down(VK_CONTROL));
        if (drag_ == Drag::MoveToolbar) release(mouse_position());
        else if (tools_.in_place) {
            compare_original(false);
            if (GetCapture() == hwnd_) ReleaseCapture();
        } else release(mouse_position());
        refresh_inspection();
        return 0;
    case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        color_shift_pressed_.reset();
        break;
    case WM_RBUTTONUP:
        selection_click_ = {};
        if (drag_ == Drag::MoveToolbar || drag_ == Drag::Thickness) { cancel_drag(); return 0; }
        if (regular_capture() && drag_ == Drag::None && !radius_dialog_ && !editor_ && !measuring_ && !tools_.eyedropper) {
            const auto item = layout_.hit(mouse_position());
            if (item == Item::Save || item == Item::SaveMenu) { show_save_menu(); return 0; }
        }
        if (tools_.in_place) { translation_menu(screen_cursor()); return 0; }
        if (!radius_dialog_ && !editor_ && !measuring_ && !tools_.eyedropper && drag_ == Drag::None && !selection_.empty()) {
            if (const auto item = layout_.hit(mouse_position())) {
                if (is_barcode_item(*item)) { show_barcode_menu(*item); return 0; }
                if (*item == Item::Watermark) { edit_watermark(); return 0; }
                if (*item == Item::Backdrop) { show_backdrop_menu(mouse_position()); return 0; }
            }
        }
        step_back();
        refresh_inspection();
        return 0;
    case WM_HSCROLL: case WM_VSCROLL:
        if (scrollable() && msg == static_cast<UINT>(vertical_viewport() ? WM_VSCROLL : WM_HSCROLL)) {
            viewport_scroll_command(LOWORD(wp));
            return 0;
        }
        break;
    case WM_MOUSEHWHEEL:
        color_shift_pressed_.reset();
        if (scrollable() && !vertical_viewport()) {
            scroll_viewport(viewport_.position + MulDiv(GET_WHEEL_DELTA_WPARAM(wp), dip(120, dpi()), WHEEL_DELTA));
            return 0;
        }
        break;
    case WM_MOUSEWHEEL: {
        color_shift_pressed_.reset();
        if (tools_.in_place || drag_ == Drag::Thickness) return 0;
        POINT mouse{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (ScreenToClient(hwnd_, &mouse) && layout_.hit({mouse.x, mouse.y}) == Item::Thickness &&
            tools_.enabled(Item::Thickness) && drag_ == Drag::None) {
            thickness_wheel_ += GET_WHEEL_DELTA_WPARAM(wp);
            const int steps = thickness_wheel_ / WHEEL_DELTA;
            thickness_wheel_ %= WHEEL_DELTA;
            if (steps) adjust_thickness(steps);
            return 0;
        }
        thickness_wheel_ = 0;
        if (selection_.empty() && auto_snap_active()) {
            cycle_snap_layer(GET_WHEEL_DELTA_WPARAM(wp) > 0, client_cursor(hwnd_));
        } else if (layout_.hit(client_cursor(hwnd_)) == Item::Backdrop && regular_capture()) {
            cycle_backdrop(GET_WHEEL_DELTA_WPARAM(wp) < 0);
        } else if (layout_.hit(client_cursor(hwnd_)) == Item::Radius) {
            const bool increase = GET_WHEEL_DELTA_WPARAM(wp) > 0;
            if (regular_capture()) set_radius_percent(radius_percent_ + (increase ? 5 : -5));
            else {
                radius_ = std::clamp(radius_ + (increase ? 3 : -3), 0, 96);
                invalidate(unite(ui_bounds(), selection_));
            }
        } else if (scrollable()) {
            scroll_viewport(viewport_.position - MulDiv(GET_WHEEL_DELTA_WPARAM(wp), dip(120, dpi()), WHEEL_DELTA));
        }
        return 0;
    }
    case WM_KEYDOWN: {
        const bool repeat = (lp & (1LL << 30)) != 0;
        if (wp == VK_SHIFT) {
            if (polyline_.active()) { move(client_cursor(hwnd_)); return 0; }
            if (!repeat) {
                color_shift_pressed_.reset();
                std::array<BYTE, 256> state;
                if (regular_capture() && !tools_.in_place && drag_ == Drag::None && GetKeyboardState(state.data()) && plain_canvas_shift(state))
                    color_shift_pressed_ = GetTickCount64();
            }
            return 0;
        }
        color_shift_pressed_.reset();
        key(static_cast<UINT>(wp), repeat);
        refresh_inspection();
        return 0;
    }
    case WM_KEYUP:
        if (wp == VK_SHIFT) {
            if (polyline_.active()) { move(client_cursor(hwnd_)); return 0; }
            const auto pressed = std::exchange(color_shift_pressed_, std::nullopt);
            if (pressed && GetTickCount64() - *pressed <= GetDoubleClickTime()) cycle_inspected_color();
            return 0;
        }
        if (tools_.in_place && wp == VK_SPACE) { compare_original(false); return 0; }
        break;
    case WM_KILLFOCUS:
        if (drag_ == Drag::Thickness) cancel_drag();
        thickness_wheel_ = 0;
        selection_click_ = {};
        color_shift_pressed_.reset();
        pointer_on_canvas_ = false;
        refresh_inspection();
        compare_original(false);
        break;
    case WM_SETFOCUS:
        pointer_on_canvas_ = frozen_->bounds().contains(client_cursor(hwnd_));
        refresh_inspection();
        break;
    case WM_SYSKEYDOWN: {
        color_shift_pressed_.reset();
        if (wp == VK_MENU) refresh_inspection();
        const auto action = canvas_action(canvas_keys(), static_cast<UINT>(wp));
        // Windows delivers Shift+F10 here even when Alt is up.
        const bool context_menu = wp == VK_F10 && down(VK_SHIFT) && !down(VK_MENU) &&
            (tools_.in_place || (tools_.focus && (is_barcode_item(*tools_.focus) || *tools_.focus == Item::Backdrop ||
              *tools_.focus == Item::Save || *tools_.focus == Item::SaveMenu)));
        if (wp == VK_RETURN || context_menu || accepts_alt_canvas_shortcut(action)) {
            key(static_cast<UINT>(wp), (lp & (1LL << 30)) != 0);
            refresh_inspection();
            return 0;
        }
        break;
    }
    case WM_SYSKEYUP:
        if (wp == VK_MENU) refresh_inspection();
        break;
    case WM_DISPLAYCHANGE: finish({}); return 0;
    case WM_CAPTURECHANGED:
        compare_original(false);
        if (drag_ != Drag::None) cancel_drag();
        return 0;
    case WM_CANCELMODE: cancel_drag(); return 0;
    case WM_CLOSE: finish({}); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            if (window_worker_.joinable()) {
                SetCursor(LoadCursorW(nullptr, IDC_APPSTARTING));
                return TRUE;
            }
            const auto mouse = client_cursor(hwnd_);
            const auto p = image_point(mouse);
            auto value = LoadCursorW(nullptr, IDC_CROSS);
            const bool inspecting = regular_capture() && (tools_.eyedropper || measuring_ || (!selection_.empty() && down(VK_MENU)));
            const auto button = layout_.hit(mouse);
            if (drag_ == Drag::MoveToolbar || button == Item::MoveToolbar) value = LoadCursorW(nullptr, IDC_SIZEALL);
            else if (drag_ == Drag::Thickness) value = LoadCursorW(nullptr, IDC_SIZEWE);
            else if (button) value = LoadCursorW(nullptr, IDC_HAND);
            else if (regular_capture() && (drag_ == Drag::MoveSelection || (selection_.contains(p) && down(VK_SPACE))))
                value = LoadCursorW(nullptr, IDC_SIZEALL);
            else if (!inspecting && tools_.active == Tool::Select) {
                const auto grip = !embedded_ || crop_before_ ? hit_handle(selection_, p, image_units(7), radius_for(selection_)) : Handle::None;
                if (grip != Handle::None) value = resize_cursor(grip);
                else if (selection_.contains(p) && (!cropping_pin_ || selection_ != frozen_->bounds())) value = LoadCursorW(nullptr, IDC_SIZEALL);
            } else if (!inspecting && tools_.active == Tool::Text && selection_.contains(p)) value = LoadCursorW(nullptr, IDC_IBEAM);
            SetCursor(value);
            return TRUE;
        }
        break;
    case finish_text: end_text(wp != 0); refresh_inspection(); return 0;
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lp) == editor_ && editor_bg_brush_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, editor_fg_color_);
            SetBkColor(dc, editor_bg_color_);
            return reinterpret_cast<LRESULT>(editor_bg_brush_);
        }
        break;
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == editor_) {
            if (HIWORD(wp) == EN_KILLFOCUS) PostMessageW(hwnd_, finish_text, 1, 0);
            else if (HIWORD(wp) == EN_CHANGE) resize_text_editor();
        }
        break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

std::wstring Overlay::toolbar_label(Item item) const {
    if (is_barcode_item(item)) return barcode_label(item);
    if (item == Item::Thickness) {
        const bool chinese = prefs_.chinese();
        const auto value = toolbar_size_value(tools_.style_tool(), tools_.thickness);
        return std::to_wstring(value) + L" · " + item_label(item, chinese, false, nullptr, false);
    }
    if (item == Item::Eyedropper && tools_.eyedropper)
        return prefs_.label(L"取色中 · 单击画面取色，Esc 取消", L"Picking color · Click a pixel, Esc to cancel");
    if (item == Item::PolylineMode) {
        return tools_.polyline
            ? prefs_.label(L"折线模式已开启 · 单击加点，双击或 Enter 完成，Esc 取消",
                           L"Polyline on · Click to add, double-click or Enter to finish, Esc to cancel")
            : prefs_.label(L"折线模式 · 单击加点，双击或 Enter 完成，Esc 取消",
                           L"Polyline · Click to add, double-click or Enter to finish, Esc to cancel");
    }
    if (item == Item::Backdrop) {
        std::wstring text = prefs_.label(L"美化衬底：", L"Backdrop: ");
        text += backdrop_style_label(backdrop_, prefs_.chinese());
        if (backdrop_ != BackdropStyle::None && backdrop_aspect_ != BackdropAspectRatio::Auto) {
            text += L" (";
            text += backdrop_aspect_label(backdrop_aspect_, prefs_.chinese());
            text += L")";
        }
        text += prefs_.label(L" · 点击切换，右键选风格与比例", L" · Click to cycle, right-click for menu");
        return text;
    }
    if (!embedded_ && editing_pin_ && (item == Item::Pin || item == Item::Copy))
        return prefs_.label(L"应用修改 · Enter", L"Apply edits · Enter");
    const auto label = [&](Item button) {
        return item_label(button, prefs_.chinese(), tools_.redacting, screenshot_canvas() ? &prefs_.canvas_keys : nullptr,
                          prefs_.screenshot_translation_review && !tools_.in_place);
    };
    const auto variant = tools_.displayed_tool(item);
    return variant == item ? label(item) : label(item) + L" · " + label(variant);
}

void Overlay::announce_focus() const {
    if (!accessibility_) return;
    const auto label = tools_.focus ? toolbar_label(*tools_.focus)
        : cropping_pin_ ? prefs_.label(L"贴图裁剪选区", L"Pin crop selection")
        : scrollable() ? prefs_.label(L"贴图标注画布", L"Pin annotation canvas")
        : embedded_ ? prefs_.label(L"拼图标注画布", L"Collage annotation canvas")
                    : prefs_.label(L"WSnip 截图选区", L"WSnip screenshot selection");
    accessibility_->SetHwndPropStr(hwnd_, msaa::client_id, CHILDID_SELF, msaa::name, label.c_str());
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, hwnd_, OBJID_CLIENT, CHILDID_SELF);
}

void Overlay::set_toolbar_focus(std::optional<Item> item) {
    if (tools_.focus == item) return;
    tools_.focus = item;
    announce_focus();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Overlay::refresh_toolbar_focus() {
    if (tools_.hover) {
        const auto target = layout_.hit(client_cursor(hwnd_));
        if (target != tools_.hover) {
            tools_.hover = target;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    if (!tools_.focus) return;
    const auto reachable = [&](Item item) { return tools_.enabled(item) && !layout_.frame(item).empty(); };
    const auto current = *tools_.focus;
    if (reachable(current)) return;
    if (current == Item::Undo || current == Item::Redo) {
        const auto other = current == Item::Undo ? Item::Redo : Item::Undo;
        if (reachable(other)) { set_toolbar_focus(other); return; }
        if (reachable(Item::Pointer)) { set_toolbar_focus(Item::Pointer); return; }
    }
    if (const auto tool = tool_for(current)) {
        if (const auto group = tool_group(*tool); group && reachable(*group)) {
            set_toolbar_focus(group);
            return;
        }
    }
    set_toolbar_focus({});
}

bool Overlay::toolbar_direction(UINT key, bool repeated) {
    if (!tools_.focus || drag_ != Drag::None) return false;
    const auto focus = *tools_.focus;
    if (key == VK_DOWN && !group_variants(focus).empty()) {
        if (repeated) return true;
        const auto selected = tools_.displayed_tool(focus);
        if (layout_.frame(selected).empty()) act(focus, true);
        if (!layout_.frame(selected).empty()) set_toolbar_focus(selected);
        return true;
    }
    const auto tool = tool_for(focus);
    const auto group = tool ? tool_group(*tool) : std::nullopt;
    if (!group || layout_.frame(focus).empty()) return false;
    if (key == VK_UP) {
        set_toolbar_focus(group);
        return true;
    }
    if (key == VK_LEFT || key == VK_RIGHT) {
        const auto variants = group_variants(*group);
        const auto count = static_cast<int>(variants.size());
        const auto at = static_cast<int>(std::ranges::find(variants, focus) - variants.begin());
        const auto next = variants[(at + (key == VK_LEFT ? count - 1 : 1)) % count];
        if (!layout_.frame(next).empty()) set_toolbar_focus(next);
        return true;
    }
    return key == VK_DOWN && repeated;
}

void Overlay::set_redaction_status(std::wstring text) {
    KillTimer(hwnd_, redaction_status_timer);
    redaction_status_ = std::move(text);
    if (!redaction_status_.empty() && !tools_.redacting) SetTimer(hwnd_, redaction_status_timer, 4500, nullptr);
    announce_description();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Overlay::announce_description() const {
    if (!accessibility_) return;
    std::wstring description(status_caption());
    if (description.empty()) {
        if (polyline_.active()) {
            description = prefs_.label(L"单击添加折线拐点。双击或 Enter 完成，Ctrl+Z 或 Delete 退一点，Esc 取消。",
                L"Click to add a vertex. Double-click or Enter to finish, Ctrl+Z or Delete to undo one point, Escape to cancel.");
        } else if (regular_capture() && selection_.empty() && layout_.buttons.empty()) {
            constexpr std::array names{L"HEX", L"RGB", L"HSL", L"HSV"};
            description = prefs_.label(L"按 Tab 或轻按 Shift 切换取色格式。拖动框选，Esc 退出。当前格式为 ",
                                       L"Press Tab or tap Shift to switch color format. Drag to select, or Escape to exit. Current format is ");
            description += names[static_cast<size_t>(prefs_.inspection_color_format)];
        } else if (screenshot_canvas())
            description = prefs_.label(L"按 Tab 浏览工具，空格激活。按下方向键展开分组。Ctrl+Z 撤销，Esc 逐层返回。",
                           L"Tab browses tools and Space activates them. Down Arrow opens a tool group. Ctrl+Z undoes a change. Escape goes back one step.");
        else description = prefs_.label(L"按 Tab 浏览工具，空格激活。按下方向键展开分组。Ctrl+Z 撤销，Esc 取消。",
                           L"Tab browses tools and Space activates them. Down Arrow opens a tool group. Ctrl+Z undoes a change. Escape cancels.");
        if (regular_capture() && tools_.active != Tool::Select) {
            description += L" · " + toolbar_label(static_cast<Item>(tools_.active));
            description += prefs_.label(L"。按住空格拖动选区。", L". Hold Space and drag to move the region.");
        }
        if (regular_capture()) {
            description += crosshair_ ? prefs_.label(L" 十字线已开启。Shift+", L" Crosshair on. Shift+") : L" Shift+";
            description += canvas_key_name(canvas_keys()[canvas_index(CanvasAction::Caliper)]);
            description += prefs_.label(L" 开关十字辅助线。", L" toggles the crosshair.");
        }
        if (measuring_)
            description += prefs_.label(L" 像素卡尺已开启。未框选时按回车可选中测量区域。",
                L" Pixel caliper on. Press Enter before selecting a region to select the measured area.");
        else if (tools_.eyedropper)
            description += prefs_.label(L" 吸管已开启。点击画面取色。", L" Eyedropper on. Click an image pixel to sample its color.");
        if (cropping_pin_ && scrollable())
            description += prefs_.label(L" 拖动时可滚动鼠标滚轮延长选区。翻页键浏览，方向键移动选区，Ctrl 加方向键调整大小。",
                L" Scroll while dragging to extend the crop. Page Up and Page Down browse, arrow keys move the crop, and Ctrl+arrows resize it.");
        else if (scrollable())
            description += prefs_.label(L"用方向键或翻页键浏览长图。", L" Use the arrow or Page Up and Page Down keys to browse the image.");
        if (!embedded_ && !editing_pin_ && selection_.empty() && auto_snap_active()) {
            description += prefs_.label(L" 吸附层级为", L" Snap layer is ");
            description += snap_layer_label();
        }
        if (has_barcode_actions())
            description += prefs_.label(L" 已找到二维码或条码，可按 Shift+Tab 选中。",
                                        L" Codes found. Press Shift+Tab to reach them.");
    }
    accessibility_->SetHwndPropStr(hwnd_, msaa::client_id, CHILDID_SELF, msaa::description, description.c_str());
    NotifyWinEvent(EVENT_OBJECT_DESCRIPTIONCHANGE, hwnd_, OBJID_CLIENT, CHILDID_SELF);
}

Point Overlay::image_point(Point p) const {
    if (!scaled_canvas() || image_frame_.empty()) return p;
    if (scrollable() && !viewport_.visible.empty()) {
        p.x = std::clamp(p.x, viewport_.visible.left, viewport_.visible.right - 1);
        p.y = std::clamp(p.y, viewport_.visible.top, viewport_.visible.bottom - 1);
    }
    auto mapped = scale_point(p, image_frame_, frozen_->bounds());
    if (image_frame_.contains(p)) {
        mapped.x = std::clamp(mapped.x, 0, frozen_->width() - 1);
        mapped.y = std::clamp(mapped.y, 0, frozen_->height() - 1);
    }
    return mapped;
}

Point Overlay::window_point(Point p) const {
    return scaled_canvas() && !image_frame_.empty() ? scale_point(p, frozen_->bounds(), image_frame_) : p;
}

Rect Overlay::window_rect(Rect r) const {
    if (!scaled_canvas() || r.empty()) return r;
    const auto start = window_point({r.left, r.top});
    const auto end = window_point({r.right, r.bottom});
    return {start.x, start.y, end.x, end.y};
}

int Overlay::image_units(int units) const {
    const auto display = dip(units, dpi());
    if (!scaled_canvas() || image_frame_.empty()) return display;
    const auto ratio = std::max(image_frame_.width(), image_frame_.height());
    return std::max(1, MulDiv(display, std::max(frozen_->width(), frozen_->height()), ratio));
}

void Overlay::invalidate(Rect area) {
    if (scaled_canvas()) { InvalidateRect(hwnd_, nullptr, FALSE); return; }
    if (area.empty()) return;
    const auto dirty = native(area.inflated(dip(10, dpi())));
    InvalidateRect(hwnd_, &dirty, FALSE);
}

Rect Overlay::ui_bounds() const {
    auto bounds = unite(unite(layout_.main, layout_.style), unite(layout_.side, selection_label_bounds(selection_, available_, dpi(), false)));
    for (const auto& button : layout_.buttons) if (is_barcode_item(button.item)) bounds = unite(bounds, button.frame);
    return bounds.empty() ? bounds : bounds.inflated(dip(8, dpi()));
}

bool Overlay::selecting_region() const {
    return drag_ == Drag::MakeSelection || drag_ == Drag::MoveSelection || drag_ == Drag::ResizeSelection;
}

void Overlay::refresh_layout() {
    const bool had_codes = has_barcode_actions();
    tools_.undo = polyline_.active() || document_.can_undo();
    tools_.redo = !polyline_.active() && document_.can_redo();
    tools_.can_clear = polyline_.active() || !document_.marks().empty();
    const bool has_history = tools_.undo || tools_.redo;
    if (scaled_canvas()) {
        RECT client{};
        GetClientRect(hwnd_, &client);
        available_ = rect(client);
        if (scrollable()) {
            layout_viewport();
        } else {
            const auto scale = static_cast<int>(GetDpiForWindow(hwnd_));
            const int margin = dip(20, scale);
            const Rect stage{margin, margin, available_.right - dip(47, scale), available_.bottom - dip(103, scale)};
            image_frame_ = aspect_fit_rect(stage, {frozen_->width(), frozen_->height()});
            const auto target = selection_.empty() ? image_frame_ : window_rect(selection_);
            const auto use = embedded_.source ? ToolbarUse::CollageSource : ToolbarUse::CollageResult;
            layout_ = layout_toolbar(target, available_, scale, tools_.style_tool(), false, use, has_history);
        }
    } else {
        const auto center = selection_.empty() ? cursor_ : handle_point(selection_, Handle::None);
        const auto on_screen = global(center);
        available_ = intersect(frozen_->bounds(), local(work_area(on_screen)));
        if (available_.empty()) available_ = frozen_->bounds();
        const int scale = monitor_dpi(on_screen);
        const bool showing_toolbar = !selection_.empty() && !selecting_region();
        const auto use = editing_pin_ ? ToolbarUse::Pin : ToolbarUse::Capture;
        const bool show_shelve = !prefs_.shelf_includes_recent && regular_capture();
        layout_ = layout_toolbar(showing_toolbar ? selection_ : Rect{}, available_, scale,
                                 tools_.style_tool(), tools_.pin_on_enter, use, has_history, toolbar_top_right_, show_shelve);
        layout_barcodes();
    }
    refresh_toolbar_focus();
    if (had_codes != has_barcode_actions()) announce_description();
}

void Overlay::position_toolbar(std::optional<Point> top_right) {
    if (toolbar_top_right_ == top_right) return;
    // During a mouse drag the hint is hidden. Damage only the panels and any relocated code badges.
    const bool dragging = drag_ == Drag::MoveToolbar && !scaled_canvas();
    const int shadow_pad = dip(8, dpi());
    auto damage = [&] {
        for (Rect panel : {layout_.main, layout_.style, layout_.side})
            if (!panel.empty()) invalidate(panel.inflated(shadow_pad));
        for (const auto& button : layout_.buttons) if (is_barcode_item(button.item)) invalidate(button.frame);
    };
    if (dragging) damage();
    toolbar_top_right_ = top_right;
    refresh_layout();
    if (dragging) damage();
    else InvalidateRect(hwnd_, nullptr, FALSE); // keyboard focus and its hint may move with the grip
}

void Overlay::annotation_changed() {
    const auto previous = ui_bounds();
    refresh_layout();
    invalidate(unite(selection_, unite(previous, ui_bounds())));
}

void Overlay::update_selection(Rect value, bool confirm_capture) {
    const auto old = unite(selection_, ui_bounds());
    const auto snap_bounds = unite(tentative_, selection_label_bounds(tentative_, available_, dpi(), true));
    const auto next = intersect(value, frozen_->bounds());
    const bool changed = selection_ != next;
    if (changed) finish_polyline();
    const bool selection_started_or_cleared = selection_.empty() != next.empty();
    if (changed) {
        selection_click_ = {};
        selected_window_ = nullptr;
        if (!window_status_.empty()) set_window_status({});
        if (selection_started_or_cleared) reset_snap();
        clear_barcode_scan();
        if (tools_.redacting || !redaction_status_.empty()) cancel_redaction();
    }
    selection_ = next;
    if (confirm_capture && selection_started_or_cleared) activate_capture_tool();
    if (next.empty()) toolbar_top_right_.reset();
    invalid_region_.reset();
    tentative_ = {};
    refresh_layout();
    invalidate(unite(unite(old, snap_bounds), unite(selection_, ui_bounds())));
    if (selection_started_or_cleared) announce_description();
    if (changed) {
        refresh_inspection(true);
        schedule_barcode_scan();
    }
}

void Overlay::paint_tip(Painter& pen, Point cursor) {
    const auto status = status_caption();
    const bool show_status = !status.empty();
    if ((!show_status && !show_hints_.value_or(prefs_.hints) && !invalid_region_ && !start_action_) || drag_ != Drag::None) return;
    const auto scale = dpi() / 96.0f;
    std::wstring caption;
    Rect area;
    const int center = available_.left + available_.width() / 2;
    const int top_anchor = available_.top + dip(66, dpi());
    const Rect hint_anchor{center, top_anchor, center, top_anchor};
    if (show_status) {
        area = layout_.main.empty() ? hint_anchor : layout_.main;
        caption = status;
    } else if (!invalid_region_ && (tools_.hover || tools_.focus)) {
        const auto target = tools_.hover ? *tools_.hover : *tools_.focus;
        area = layout_.frame(target);
        caption = toolbar_label(target);
    } else if (invalid_region_ || selection_.empty()) {
        if (invalid_region_) caption = *invalid_region_ == Output::Scroll
            ? prefs_.label(L"请在单屏内框选至少 48 × 64 DIP，并留出操作栏空间。", L"Select at least 48 × 64 on one display and leave room for the controls.")
            : prefs_.label(L"请在单屏内框选至少 48 × 48 DIP 的录屏范围。", L"Select a recording region of at least 48 × 48 on one display.");
        else if (start_action_ == Output::Scroll) caption = prefs_.label(L"框选要滚动的区域 · Esc 取消", L"Select a scrolling region · Esc to cancel");
        else if (start_action_ == Output::Formula) caption = prefs_.label(L"框选公式 · Esc 取消", L"Select a formula · Esc to cancel");
        else if (start_action_ == Output::Ocr || start_action_ == Output::SilentOcr)
            caption = prefs_.label(L"框选要识字的区域 · Esc 取消", L"Select the text region · Esc to cancel");
        else if (start_action_ == Output::Translate) caption = prefs_.label(L"框选要翻译的区域 · Esc 取消", L"Select a region to translate · Esc to cancel");
        else if (start_action_ == Output::Record) caption = prefs_.label(L"框选要录制的区域 · Esc 取消", L"Select a region to record · Esc to cancel");
        else if (tools_.active != Tool::Select) {
            caption = prefs_.label(L"拖动框选  ·  ", L"Drag to select  ·  ");
            caption += toolbar_label(static_cast<Item>(tools_.active));
        }
        else if (auto_snap_active() && snap_layer_ == SnapLayer::Window)
            caption = prefs_.label(L"Alt+单击截取独立窗口", L"Alt+click captures the isolated window");
        else caption = prefs_.label(L"拖动框选   ·   Esc 取消", L"Drag to select   ·   Esc to cancel");
        area = hint_anchor;
    } else return;
    const auto measured = pen.measure(caption, 12 * scale, true);
    const int width = std::min(available_.width(), measured.x + dip(18, dpi())), height = measured.y + dip(9, dpi());
    const int left = std::clamp(area.left + (area.width() - width) / 2, available_.left,
                                std::max(available_.left, available_.right - width));
    int top = area.top - height - dip(8, dpi());
    if (top < available_.top) top = (show_status && !layout_.style.empty() ? layout_.style.bottom : area.bottom) + dip(5, dpi());
    const Rect tip{left, top, left + width, top + height};
    if (!show_status && !selection_.empty() && tip.contains(cursor)) return;
    if (palette_.contrast) {
        pen.round(tip, 5 * scale, palette_.panel);
        pen.round_border(tip, 5 * scale, palette_.edge);
    } else {
        const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
        paint_porcelain_panel(pen, tip, 6.0f * scale, theme, scale, true);
    }
    pen.centered(tip, caption, 12 * scale, palette_.contrast ? palette_.ink : UiTheme::load(prefs_.appearance, prefs_.surface_style).ink_primary, true);
}

Rect Overlay::hit_mark_box() const {
    if (!selected_ || *selected_ >= document_.marks().size()) return {};
    const auto& mark = *document_.marks()[*selected_];
    return mark.bounds().inflated(std::max(2, static_cast<int>(mark.size / 2)));
}

void Overlay::paint() {
    PAINTSTRUCT state{};
    BeginPaint(hwnd_, &state);
    struct End {
        HWND window;
        PAINTSTRUCT& state;
        ~End() { EndPaint(window, &state); }
    } finish_paint{hwnd_, state};
    if (ended_ || !surface_.open(graphics_, hwnd_, *frozen_, !scaled_canvas())) return;
    auto& target = *surface_.target.Get();
    if (scrollable()) {
        if (!prepare_viewport_bitmap(target)) return;
    } else if (embedded_ && !surface_.bitmap) {
        surface_.bitmap = make_bitmap(target, proxy_.empty() ? *frozen_ : proxy_);
    }
    if (!surface_.bitmap || (scaled_canvas() && image_frame_.empty())) return;
    const auto clip = scaled_canvas() ? available_ : update_all_ ? frozen_->bounds() : rect(state.rcPaint);
    update_all_ = false;
    if (clip.empty()) return;
    target.BeginDraw();
    paint_area(target, clip);
    if (painted_guides_ != guides_) {
        const auto redraw = [&](Rect band) {
            if (band.empty()) return;
            const auto pixels = intersect(frozen_->bounds(), band.inflated(1));
            if (intersect(pixels, clip) != pixels) paint_area(target, pixels);
        };
        for (size_t i = 0; i < guides_.size(); ++i) {
            if (guides_[i] == painted_guides_[i]) continue;
            redraw(painted_guides_[i]);
            redraw(guides_[i]);
        }
        painted_guides_ = guides_;
    }
    if (FAILED(target.EndDraw())) {
        translation_bitmaps_.clear();
        effects_.clear();
        surface_.reset();
        update_all_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Overlay::paint_area(ID2D1HwndRenderTarget& target, Rect clip) {
    target.PushAxisAlignedClip(box(clip), D2D1_ANTIALIAS_MODE_ALIASED);
    if (scaled_canvas()) {
        const auto stage_theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
        const D2D1_COLOR_F stage_bg = palette_.contrast ? palette_.panel
                                    : (stage_theme.dark ? color(0xff0b0d11u) : color(0xffe4e9f2u));
        target.Clear(stage_bg);
        if (!scrollable()) {
            if (!palette_.contrast && !image_frame_.empty()) {
                Painter stage_pen(target, graphics_);
                const int sh = std::max(1, dip(2, dpi()));
                stage_pen.round(image_frame_.inflated(std::max(1, dip(1, dpi()))).offset(0, sh),
                                4.0f * dpi() / 96.0f,
                                color(stage_theme.dark ? 0x55000000u : 0x1c0f1a2eu));
                stage_pen.border(image_frame_.inflated(1), stage_theme.border_strong, std::max(1.0f, dpi() / 96.0f));
            }
            target.DrawBitmap(surface_.bitmap.Get(), box(image_frame_), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        target.PushAxisAlignedClip(box(scrollable() ? viewport_.visible : image_frame_), D2D1_ANTIALIAS_MODE_ALIASED);
        target.SetTransform(D2D1::Matrix3x2F::Scale(static_cast<float>(image_frame_.width()) / frozen_->width(),
            static_cast<float>(image_frame_.height()) / frozen_->height()) *
            D2D1::Matrix3x2F::Translation(static_cast<float>(image_frame_.left), static_cast<float>(image_frame_.top)));
        if (scrollable()) target.DrawBitmap(surface_.bitmap.Get(), box(viewport_.source), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else target.DrawBitmap(surface_.bitmap.Get(), nullptr, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    Painter pen(target, graphics_);
    const auto active = selection_.empty() ? snap_display_rect() : selection_;
    const auto shade = color(0x66020a17);
    shade_outside(pen, frozen_->bounds(), active, shade);
    const int rounding = radius_for(active);
    if (rounding && !intersect(active, clip).empty()) {
        refresh_rounded_geometry(active, rounding);
        if (rounded_corners_) target.FillGeometry(rounded_corners_.Get(), pen.brush(shade));
    }
    if (!selection_.empty()) {
        const bool moving = drag_ == Drag::MoveMark || drag_ == Drag::ResizeMark || drag_ == Drag::Thickness;
        if (!rounding || !intersect(selection_, clip).empty()) {
            const bool masked = rounding && rounded_corners_ &&
                (!document_.marks().empty() || draft_ || tools_.watermark || showing_translation());
            if (masked) target.PushLayer(D2D1::LayerParameters(box(selection_), rounded_mask_.Get()), nullptr);
            draw_marks(pen, document_, *frozen_, selection_, effects_, draft_ ? &*draft_ : nullptr,
                       moving && draft_ ? selected_ : text_index_, proxy_.empty() ? nullptr : &proxy_, viewport_.source);
            if (editor_ && text_callout_tail_) {
                RECT er{};
                GetWindowRect(editor_, &er);
                MapWindowPoints(nullptr, hwnd_, reinterpret_cast<LPPOINT>(&er), 2);
                Mark preview;
                preview.tool = Tool::Text;
                preview.from = text_origin_;
                preview.callout_tail = text_callout_tail_;
                preview.color = tools_.selected_color;
                preview.size = text_index_ ? document_.marks()[*text_index_]->size : mark_size(Tool::Text, tools_.thickness);
                preview.measured_text = {
                    std::max(24, image_point({er.right, er.bottom}).x - text_origin_.x),
                    std::max(20, image_point({er.right, er.bottom}).y - text_origin_.y),
                };
                draw_mark(pen, preview, selection_);
            }
            paint_translation(pen);
            if (tools_.watermark) {
                if (watermark_layout_.region != selection_ || watermark_layout_.corner_radius != rounding)
                    watermark_layout_ = layout_watermark(graphics_, *frozen_, selection_, active_watermark_, rounding);
                const auto visible = scrollable() ? viewport_.source : scaled_canvas() ? selection_ : clip;
                draw_watermark(pen, watermark_layout_, visible);
            }
            if (masked) target.PopLayer();
        }
        if (!regular_capture() && effective_radius() > 0) {
            const auto radius = std::min({effective_radius(), selection_.width() / 2, selection_.height() / 2});
            pen.round_border(selection_, static_cast<float>(radius), color(0x99ffffff));
        }
        if (polyline_.active()) {
            const auto point = polyline_.last();
            const float scale = static_cast<float>(image_units(10)) / 10;
            pen.circle(point, 3.5f * scale, color(tools_.selected_color));
            pen.ring(point, 3.5f * scale, palette_.contrast ? palette_.ink : color(0xffffffff), 1.5f * scale);
        }
        const bool show_selection_handles = !editor_ && !tools_.in_place && drag_ != Drag::Draw && drag_ != Drag::Erase &&
            selected_ && *selected_ < document_.marks().size();
        if (show_selection_handles) {
            const Mark& active_mark = (moving && draft_) ? *draft_ : *document_.marks()[*selected_];
            const auto type = active_mark.tool;
            const float scale = static_cast<float>(image_units(100)) / 100.0f;
            const auto outer = palette_.contrast ? palette_.panel : color(0xffffffff);
            const auto rim = palette_.contrast ? outer : color(0xccffffff);
            const auto inner = palette_.contrast ? palette_.ink : palette_.blue;
            const auto handle_dot = [&](Point center, float radius, float core) {
                pen.circle(center, radius * scale, outer);
                pen.circle(center, core * scale, inner);
            };
            if (line_tool(type)) {
                if (active_mark.polyline || active_mark.anchors.size() < max_curve_anchors) {
                    const auto segs = curve_segments(active_mark);
                    const auto arm = image_units(2);
                    for (const auto& seg : segs) {
                        if (std::hypot(seg.p3.x - seg.p0.x, seg.p3.y - seg.p0.y) < min_curve_insert_length * scale) continue;
                        const auto mid = cubic_midpoint(seg);
                        const Point mp{static_cast<int>(std::lround(mid.x)), static_cast<int>(std::lround(mid.y))};
                        pen.circle(mp, 4.2f * scale, rim);
                        pen.ring(mp, 4.2f * scale, inner, 1.3f * scale);
                        pen.line({mp.x - arm, mp.y}, {mp.x + arm, mp.y}, inner, 1.2f * scale);
                        pen.line({mp.x, mp.y - arm}, {mp.x, mp.y + arm}, inner, 1.2f * scale);
                    }
                }
                for (const Point pt : active_mark.anchors) handle_dot(pt, 5.0f, 3.4f);
                for (const Point pt : {active_mark.from, active_mark.to}) handle_dot(pt, 4.8f, 3.2f);
            } else if (type == Tool::Number) {
                const float r = std::max(10.0f, active_mark.size) + 3.0f * scale;
                pen.ring(active_mark.from, r, rim, 2.5f * scale);
                pen.ring(active_mark.from, r, inner, 1.3f * scale);
                if (active_mark.to != active_mark.from) handle_dot(active_mark.to, 4.5f, 3.0f);
            } else {
                const auto hint = intersect(selection_,
                    active_mark.tool == Tool::Text
                        ? active_mark.text_box().inflated(2)
                        : (moving && draft_ ? draft_->bounds().inflated(3) : hit_mark_box()));
                if (!hint.empty()) {
                    pen.border(hint, rim, 3 * scale);
                    pen.border(hint, inner, scale);
                    for (const auto handle : handles) handle_dot(handle_point(hint, handle), 4.0f, 2.7f);
                }
                if (type == Tool::Text && active_mark.callout_tail) handle_dot(*active_mark.callout_tail, 5.5f, 3.8f);
            }
        }
        if (drag_ == Drag::Erase) {
            const auto eraser = static_cast<float>(image_units(annotation_block_size(tools_.thickness)));
            pen.ring(cursor_, eraser + 1, color(0xddffffff));
            pen.ring(cursor_, eraser, palette_.blue);
        }
    }
    if (scaled_canvas()) {
        target.SetTransform(D2D1::Matrix3x2F::Identity());
        target.PopAxisAlignedClip();
        if (cropping_pin_ || crop_before_) {
            paint_selection(pen, window_rect(active), available_, dpi(), palette_, selection_.empty() || drag_ == Drag::MakeSelection,
                            prefs_.chinese(), {active.width(), active.height()}, cropping_pin_ ? L"" : nullptr, 0,
                            prefs_.appearance, prefs_.surface_style);
        }
    } else paint_selection(pen, active, available_, dpi(), palette_, selection_.empty() || drag_ == Drag::MakeSelection,
                          prefs_.chinese(), selection_.empty() ? Point{tentative_.width(), tentative_.height()} : Point{},
                          selection_.empty() ? snap_layer_label() : L"", rounding,
                          prefs_.appearance, prefs_.surface_style, regular_capture() ? backdrop_ : BackdropStyle::None);
    paint_crosshair(pen);
    tools_.rounded = effective_radius() != 0 || radius_dialog_;
    tools_.backdrop = regular_capture() ? backdrop_ : BackdropStyle::None;
    tools_.cropping = crop_before_.has_value();
    paint_toolbar(pen, layout_, tools_, palette_, prefs_.chinese(), editing_pin_, prefs_.appearance, prefs_.surface_style);
    paint_barcodes(pen);
    paint_tip(pen, window_point(cursor_));
    paint_inspection(pen, clip);
    target.PopAxisAlignedClip();
}

Point Overlay::clamped_to_selection(Point p) const {
    return {std::clamp(p.x, selection_.left, selection_.right), std::clamp(p.y, selection_.top, selection_.bottom)};
}

void Overlay::press(Point mouse, bool double_click) {
    const auto previous_click = std::exchange(selection_click_, {});
    if (radius_dialog_) {
        if (layout_.hit(mouse) == Item::Radius) {
            toggle_radius_dialog(down(VK_MENU));
            return;
        }
        close_radius_dialog();
    }
    if (ended_) return;
    const auto button = layout_.hit(mouse);
    end_text(true);
    SetFocus(hwnd_);
    set_toolbar_focus({});
    if (button == Item::Thickness && tools_.enabled(*button)) {
        thickness_wheel_ = 0;
        thickness_before_drag_ = tools_.thickness;
        drag_ = Drag::Thickness;
        SetCapture(hwnd_);
        if (GetCapture() != hwnd_) { cancel_drag(); return; }
        tools_.hover = Item::Thickness;
        preview_thickness(mouse.x);
        return;
    }
    if (button == Item::MoveToolbar && !double_click) {
        toolbar_before_drag_ = toolbar_top_right_;
        toolbar_grab_offset_ = {layout_.main.right - mouse.x, layout_.main.top - mouse.y};
        drag_ = Drag::MoveToolbar;
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE); // hide the hover hint
        return;
    }
    if (button) {
        if (!double_click || button == Item::MoveToolbar) act(*button, true);
        return;
    }
    if (layout_.main.contains(mouse) || layout_.style.contains(mouse) || layout_.side.contains(mouse)) return;
    if (tools_.in_place) {
        if (selection_.contains(mouse) && showing_translation()) { SetCapture(hwnd_); compare_original(true); }
        return;
    }
    if (scaled_canvas() && !(scrollable() ? viewport_.visible : image_frame_).contains(mouse)) {
        finish_polyline();
        return;
    }
    const auto p = image_point(mouse);
    cursor_ = p;
    if (pick_annotation_color()) return;
    if (polyline_.active()) {
        if (double_click || !selection_.contains(p)) finish_polyline(double_click);
        else {
            polyline_.add(p, down(VK_SHIFT), selection_, image_units(2));
            update_polyline();
            annotation_changed();
        }
        return;
    }
    const bool space_move = regular_capture() && selection_.contains(p) && down(VK_SPACE);
    if (double_click && !space_move) {
        if (crop_before_) { cancel_drag(); act(Item::Crop); return; }
        if (selection_.contains(p)) {
            if (selected_ && *selected_ < document_.marks().size()) {
                size_t idx{};
                const auto ep = hit_mark_endpoint(*document_.marks()[*selected_], p, &idx);
                if (ep == EndpointHandle::CurveAnchor) {
                    Mark updated = *document_.marks()[*selected_];
                    if (idx < updated.anchors.size()) {
                        updated.anchors.erase(updated.anchors.begin() + static_cast<ptrdiff_t>(idx));
                        document_.replace(*selected_, std::move(updated));
                        annotation_changed();
                        return;
                    }
                } else if (ep == EndpointHandle::TextTail) {
                    Mark updated = *document_.marks()[*selected_];
                    updated.callout_tail.reset();
                    document_.replace(*selected_, std::move(updated));
                    annotation_changed();
                    return;
                }
            }
            if (tools_.active != Tool::Eraser) {
                const auto mark = document_.hit(p, image_units(8));
                if (mark && document_.marks()[*mark]->tool == Tool::Text) { begin_text(p, mark); return; }
            }
            if (tools_.active == Tool::Select) {
                if (start_action_) { confirm_start_action(down(VK_MENU)); return; }
                if (!screenshot_canvas()) {
                    finish(editing_pin_ ? Output::Apply : tools_.pin_on_enter ? Output::Pin : Output::Copy);
                    return;
                }
            }
        }
    }
    anchor_ = p;
    before_ = selection_;
    endpoint_handle_ = EndpointHandle::None;
    if ((embedded_ && crop_before_) || (cropping_pin_ && tools_.active == Tool::Select)) {
        handle_ = hit_handle(selection_, p, image_units(7));
        if (handle_ != Handle::None) drag_ = Drag::ResizeSelection;
        else if (selection_.contains(p) && selection_ != frozen_->bounds() && !down(VK_SHIFT)) drag_ = Drag::MoveSelection;
        else drag_ = Drag::MakeSelection;
        SetCapture(hwnd_);
        return;
    }
    const auto prior_mark = hit_mark_box();
    const auto check_selected_handle = [&]() -> bool {
        if (!selected_ || *selected_ >= document_.marks().size()) return false;
        const auto& mark = *document_.marks()[*selected_];
        endpoint_handle_ = hit_mark_endpoint(mark, p, &curve_anchor_index_);
        if (endpoint_handle_ != EndpointHandle::None) {
            handle_ = Handle::None;
            drag_ = Drag::ResizeMark;
            return true;
        }
        if (mark.tool != Tool::Line && mark.tool != Tool::Arrow && mark.tool != Tool::Number) {
            const Rect box_for_handle = mark.tool == Tool::Text ? mark.text_box().inflated(2) : prior_mark;
            handle_ = hit_handle(box_for_handle, p, image_units(7));
            if (handle_ != Handle::None) {
                drag_ = Drag::ResizeMark;
                return true;
            }
        }
        return false;
    };
    if (space_move) {
        select_mark({});
        drag_ = Drag::MoveSelection;
    } else if (!selection_.empty() && tools_.active == Tool::Select) {
        const auto prior_bar = ui_bounds();
        const auto grip = hit_handle(selection_, p, image_units(7), radius_for(selection_));
        if (grip != Handle::None && (!editing_pin_ || cropping_pin_)) {
            handle_ = grip;
            drag_ = Drag::ResizeSelection;
        } else if (selection_.contains(p)) {
            if (!check_selected_handle()) {
                select_mark(document_.hit(p, image_units(8)));
                if (selected_) {
                    drag_ = Drag::MoveMark;
                } else if (!editing_pin_ || cropping_pin_) drag_ = Drag::MoveSelection;
            }
        }
        refresh_layout();
        invalidate(unite(unite(prior_mark, hit_mark_box()), unite(prior_bar, ui_bounds())));
    }
    if (drag_ == Drag::None && (selection_.empty() || !selection_.contains(p))) {
        if (editing_pin_ && !cropping_pin_) return;
        select_mark({});
        drag_ = Drag::MakeSelection;
    } else if (drag_ == Drag::None && tools_.active != Tool::Select) {
        if (tools_.active == Tool::Eraser) {
            select_mark({});
            sweep_ = {clamped_to_selection(p)};
            drag_ = Drag::Erase;
        } else {
            // Direct-grab: resize an already selected mark's handles or drag an existing non-mask mark
            // directly without switching to Select (Ctrl+Click also grabs Mosaic/Blur/Spotlight).
            bool grabbed = check_selected_handle();
            if (!grabbed) {
                if (const auto hit = document_.hit(p, image_units(8))) {
                    const auto hit_tool = document_.marks()[*hit]->tool;
                    if ((tools_.active != Tool::Text || hit_tool == Tool::Text) &&
                        (!is_mask_tool(hit_tool) || down(VK_CONTROL))) {
                        select_mark(hit);
                        drag_ = Drag::MoveMark;
                        grabbed = true;
                    }
                }
            }
            if (grabbed) {
                annotation_changed();
            } else {
                select_mark({});
                draft_ = new_mark(clamped_to_selection(p));
                drag_ = Drag::Draw;
                invalidate(unite(prior_mark, draft_->bounds().inflated(static_cast<int>(draft_->size * 2))));
            }
        }
    }
    if (drag_ == Drag::MoveSelection && !space_move && regular_capture() && !measuring_) {
        const int distance = dip(8, dpi());
        const bool repeats_click = previous_click.released_at && GetTickCount64() - previous_click.released_at <= GetDoubleClickTime() &&
            std::abs(p.x - previous_click.point.x) <= distance && std::abs(p.y - previous_click.point.y) <= distance;
        selection_click_ = {p, 0, true, repeats_click};
    }
    if (drag_ == Drag::MakeSelection && tools_.redacting) cancel_redaction();
    if (selecting_region()) {
        const auto old_bounds = ui_bounds();
        stop_snap_timer();
        stop_control_dwell();
        clear_barcode_scan();
        refresh_layout();
        invalidate(unite(selection_, old_bounds));
    } else if (!barcodes_.empty() && dragging_mask()) annotation_changed();
    if (drag_ != Drag::None) SetCapture(hwnd_);
}

void Overlay::move(Point mouse) {
    if (ended_) return;
    if (drag_ == Drag::Thickness) { preview_thickness(mouse.x); return; }
    if (drag_ == Drag::MoveToolbar) {
        const Point target{mouse.x + toolbar_grab_offset_.x, mouse.y + toolbar_grab_offset_.y};
        if (target != Point{layout_.main.right, layout_.main.top}) position_toolbar(target);
        return;
    }
    const auto p = image_point(mouse);
    const auto old_cursor = cursor_;
    cursor_ = p;
    if (drag_ == Drag::None) {
        const auto hover = layout_.hit(mouse);
        if (hover != tools_.hover) {
            tools_.hover = hover;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (polyline_.active()) {
            const bool over_canvas = !scaled_canvas() || (scrollable() ? viewport_.visible : image_frame_).contains(mouse);
            if (over_canvas && selection_.contains(p) && !layout_.main.contains(mouse) &&
                !layout_.side.contains(mouse) && !layout_.style.contains(mouse) && !hover)
                update_polyline(p, down(VK_SHIFT));
            else update_polyline();
        }
        if (selection_.empty()) update_snap(p);
        return;
    }
    const Point delta{p.x - anchor_.x, p.y - anchor_.y};
    if (drag_ == Drag::MakeSelection) {
        if (down(VK_SPACE) && !selection_.empty()) {
            const Point step{p.x - old_cursor.x, p.y - old_cursor.y};
            if (step != Point{}) {
                const auto moved = move_inside(selection_, step, frozen_->bounds());
                anchor_ = {anchor_.x + (moved.left - selection_.left), anchor_.y + (moved.top - selection_.top)};
                update_selection(moved);
            }
        } else if (std::abs(delta.x) + std::abs(delta.y) >= image_units(3)) {
            const Point end = down(VK_SHIFT) ? constrain_square(anchor_, p, frozen_->bounds()) : p;
            update_selection(between(anchor_, end));
        }
    } else if (drag_ == Drag::MoveSelection) {
        // Stay in click mode until the pointer passes the drag threshold.
        if (selection_click_.pending && std::abs(delta.x) + std::abs(delta.y) < image_units(4)) return;
        selection_click_ = {};
        if (delta != Point{}) update_selection(move_inside(before_, delta, frozen_->bounds()));
    } else if (drag_ == Drag::ResizeSelection) {
        auto edge = p;
        if (radius_for(before_)) {
            // The pointer starts on the inset grip. Apply its motion to the original edge.
            const auto start = handle_point(before_, handle_);
            edge = {start.x + delta.x, start.y + delta.y};
        }
        update_selection(resize(before_, handle_, edge, frozen_->bounds()));
    } else if (drag_ == Drag::Draw && draft_) {
        const auto old = draft_->bounds();
        auto end = clamped_to_selection(p);
        if (down(VK_SHIFT)) {
            if (draft_->tool == Tool::Rectangle || draft_->tool == Tool::Ellipse || draft_->tool == Tool::Spotlight)
                end = constrain_square(draft_->from, end, selection_);
            else if (draft_->tool == Tool::Line || draft_->tool == Tool::Arrow)
                end = snap_45_degrees(draft_->from, p, selection_);
        }
        if (draft_->tool == Tool::Text) {
            const Point target = clamped_to_selection(anchor_);
            if (std::hypot(static_cast<double>(end.x - target.x), static_cast<double>(end.y - target.y)) >= image_units(10)) {
                const Point box_sz{image_units(104), std::max(image_units(28), static_cast<int>(draft_->size * 1.45f))};
                draft_->callout_tail = target;
                draft_->measured_text = box_sz;
                draft_->from = callout_box_origin(target, end, box_sz, selection_);
                draft_->to = end;
            } else {
                draft_->callout_tail.reset();
                draft_->measured_text = {};
                draft_->from = draft_->to = target;
            }
        } else {
            draft_->to = end;
            if (freehand(draft_->tool) && draft_->path.back() != end) draft_->path.push_back(end);
        }
        invalidate(draft_->tool == Tool::Spotlight ? selection_ : unite(old, draft_->bounds()).inflated(static_cast<int>(draft_->size * 5) + 16));
    } else if (drag_ == Drag::Erase) {
        const auto next = clamped_to_selection(p);
        if (next != sweep_.back()) sweep_.push_back(next);
        invalidate(between(old_cursor, p).inflated(dip(annotation_block_size(tools_.thickness) + 5, dpi())));
    } else if (selected_ && (drag_ == Drag::MoveMark || drag_ == Drag::ResizeMark)) {
        const auto& existing = *document_.marks()[*selected_];
        const auto old = draft_ ? draft_->bounds() : hit_mark_box();
        if (drag_ == Drag::MoveMark) {
            const Point locked = constrain_shift_move(delta, down(VK_SHIFT));
            const Point clamped = clamp_annotation_translation(existing.bounds(), locked, selection_, existing.tool == Tool::Spotlight);
            draft_ = existing.moved(clamped);
        } else if (endpoint_handle_ != EndpointHandle::None) {
            auto updated = existing;
            auto end = clamped_to_selection(p);
            if (endpoint_handle_ == EndpointHandle::From || endpoint_handle_ == EndpointHandle::To) {
                const Point opposite = endpoint_handle_ == EndpointHandle::From
                    ? (existing.anchors.empty() ? existing.to : existing.anchors.front())
                    : (existing.anchors.empty() ? existing.from : existing.anchors.back());
                if (down(VK_SHIFT) && (existing.tool == Tool::Line || existing.tool == Tool::Arrow))
                    end = snap_45_degrees(opposite, p, selection_);
                if (endpoint_handle_ == EndpointHandle::From) updated.from = end;
                else updated.to = end;
            } else if (endpoint_handle_ == EndpointHandle::CurveAnchor) {
                if (curve_anchor_index_ < updated.anchors.size()) updated.anchors[curve_anchor_index_] = end;
            } else if (endpoint_handle_ == EndpointHandle::CurveInsert) {
                if (updated.polyline || updated.anchors.size() < max_curve_anchors) {
                    const size_t pos = std::min(curve_anchor_index_, updated.anchors.size());
                    updated.anchors.insert(updated.anchors.begin() + static_cast<ptrdiff_t>(pos), end);
                }
            } else if (endpoint_handle_ == EndpointHandle::TextTail) {
                const Rect tb = existing.text_box();
                const Point center{(tb.left + tb.right) / 2, (tb.top + tb.bottom) / 2};
                updated.callout_tail = down(VK_SHIFT) ? snap_45_degrees(center, end, selection_) : end;
            }
            draft_ = std::move(updated);
        } else {
            const Rect base_rect = existing.tool == Tool::Text ? existing.text_box() : intersect(existing.bounds(), selection_);
            draft_ = scale_mark(existing, resize(base_rect, handle_, p, selection_));
        }
        invalidate(existing.tool == Tool::Spotlight ? selection_ : unite(old, draft_->bounds()).inflated(static_cast<int>(existing.size * 5) + 16));
    }
}

void Overlay::release(Point mouse) {
    if (ended_ || drag_ == Drag::None) return;
    const auto prior = drag_;
    const auto p = image_point(mouse);
    move(mouse);
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (prior == Drag::Thickness) {
        finish_thickness(true);
        move(mouse);
        return;
    }
    if (prior == Drag::MoveToolbar) {
        move(mouse);
        return;
    }
    if (prior == Drag::MoveSelection && selection_click_.pending) {
        if (selection_click_.armed) {
            selection_click_ = {};
            finish(tools_.pin_on_enter ? Output::Pin : Output::Copy);
            return;
        }
        selection_click_ = {p, GetTickCount64()};
    }
    if (prior == Drag::MakeSelection && std::abs(p.x - anchor_.x) + std::abs(p.y - anchor_.y) < image_units(3)) {
        if (before_.empty() && select_caliper_region()) return;
        if (before_.empty() && auto_snap_active() && snap_layer_ == SnapLayer::Window && down(VK_MENU) && !start_action_) {
            start_isolated_window(p, false);
            return;
        }
        if (auto_snap_active()) {
            const auto* candidate = candidate_at(p);
            update_selection(snap_at(p, true));
            if (candidate && !selection_.empty() && (snap_layer_ == SnapLayer::Control || snap_layer_ == SnapLayer::Window) &&
                intersect(candidate->bounds, selection_) == selection_) selected_window_ = candidate;
        } else update_selection(before_);
    } else if (prior == Drag::Draw && draft_) {
        if (draft_->polyline && std::hypot(p.x - anchor_.x, p.y - anchor_.y) < image_units(2)) {
            polyline_.begin(draft_->tool, draft_->from);
            draft_.reset();
            annotation_changed();
            announce_description();
            return;
        }
        if (draft_->tool == Tool::Text) {
            const Point open_at = draft_->callout_tail ? draft_->from : clamped_to_selection(anchor_);
            const auto tail = draft_->callout_tail;
            draft_.reset();
            endpoint_handle_ = EndpointHandle::None;
            begin_text(open_at, std::nullopt, tail);
            invalidate(selection_);
            return;
        }
        if (draft_->tool == Tool::Number) {
            const float radius = static_cast<float>(std::max(10, static_cast<int>(draft_->size)));
            if (std::hypot(draft_->to.x - draft_->from.x, draft_->to.y - draft_->from.y) <= radius * 1.15f)
                draft_->to = draft_->from;
        }
        const bool auto_select = !freehand(draft_->tool);
        commit_mark(std::move(*draft_), auto_select);
    } else if ((prior == Drag::MoveMark || prior == Drag::ResizeMark) && draft_ && selected_ && p != anchor_) {
        if (draft_->tool == Tool::Number && endpoint_handle_ == EndpointHandle::To) {
            const float radius = static_cast<float>(std::max(10, static_cast<int>(draft_->size)));
            if (std::hypot(draft_->to.x - draft_->from.x, draft_->to.y - draft_->from.y) <= radius * 1.15f)
                draft_->to = draft_->from;
        }
        if (draft_->tool == Tool::Text && prior == Drag::ResizeMark) measure_text_mark(*draft_);
        document_.replace(*selected_, std::move(*draft_));
        select_mark(selected_);
    } else if (prior == Drag::Erase) document_.erase(sweep_, static_cast<float>(image_units(annotation_block_size(tools_.thickness))));
    endpoint_handle_ = EndpointHandle::None;
    draft_.reset();
    sweep_.clear();
    const auto old_toolbar = ui_bounds();
    if (prior == Drag::MakeSelection && selection_ != before_) activate_capture_tool();
    refresh_layout();
    invalidate(unite(selection_, unite(old_toolbar, ui_bounds())));
    if (prior == Drag::MakeSelection || prior == Drag::ResizeSelection || prior == Drag::MoveSelection) {
        if (start_action_ && !selection_.empty()) confirm_start_action(down(VK_MENU));
        else schedule_barcode_scan();
    }
}

void Overlay::cancel_drag() {
    selection_click_ = {};
    if (drag_ == Drag::None) return;
    const auto prior = drag_;
    drag_ = Drag::None;
    if (prior != Drag::MoveToolbar && prior != Drag::Thickness) draft_.reset();
    sweep_.clear();
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (prior == Drag::Thickness) { finish_thickness(false); return; }
    if (prior == Drag::MoveToolbar) { position_toolbar(toolbar_before_drag_); return; }
    if (prior == Drag::MakeSelection || prior == Drag::MoveSelection || prior == Drag::ResizeSelection) {
        update_selection(before_);
        if (selection_.empty()) update_snap(cursor_);
        schedule_barcode_scan();
    } else {
        if (!barcodes_.empty()) refresh_layout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Overlay::step_back() {
    color_shift_pressed_.reset();
    if (editor_) { end_text(false); return; }
    if (radius_dialog_) { close_radius_dialog(); return; }
    if (tools_.in_place) { stop_translation(); return; }
    if (escape_inspection()) return;
    if (tools_.redacting) { cancel_redaction(); return; }
    if (drag_ != Drag::None) { cancel_drag(); return; }
    if (polyline_.active()) { finish_polyline(false, true); return; }
    if (crop_before_) {
        const auto original = *crop_before_;
        crop_before_.reset();
        update_selection(original);
        return;
    }
    if (selected_) {
        select_mark({});
        annotation_changed();
        return;
    }
    if (regular_capture() && tools_.active != Tool::Select) { switch_tool(Tool::Select); announce_description(); return; }
    if (!regular_capture() || selection_.empty()) { finish({}); return; }

    document_ = {};
    active_watermark_ = {};
    watermark_layout_ = {};
    radius_ = 0;
    backdrop_ = BackdropStyle::None;
    backdrop_aspect_ = BackdropAspectRatio::Auto;
    tools_.backdrop = BackdropStyle::None;
    tools_.watermark = false;
    tools_.hover.reset();
    if (tools_.focus) {
        tools_.focus.reset();
        announce_focus();
    }
    update_selection({});
    update_snap(cursor_);
}

Overlay::EndpointHandle Overlay::hit_mark_endpoint(const Mark& mark, Point p, size_t* index) const {
    const double tol = static_cast<double>(image_units(9));
    if (line_tool(mark.tool)) {
        // Prefer the closest real vertex before considering insertion handles, even on very short segments.
        EndpointHandle closest = EndpointHandle::None;
        double best = tol;
        const auto consider = [&](Point vertex, EndpointHandle kind, size_t i = 0) {
            const auto distance = std::hypot(double(p.x) - vertex.x, double(p.y) - vertex.y);
            if (distance > best || (distance == best && closest != EndpointHandle::None)) return;
            closest = kind;
            best = distance;
            if (index) *index = i;
        };
        consider(mark.from, EndpointHandle::From);
        consider(mark.to, EndpointHandle::To);
        for (size_t i = 0; i < mark.anchors.size(); ++i) consider(mark.anchors[i], EndpointHandle::CurveAnchor, i);
        if (closest != EndpointHandle::None) return closest;
        if (mark.polyline || mark.anchors.size() < max_curve_anchors) {
            const auto segs = curve_segments(mark);
            const auto minimum = min_curve_insert_length * image_units(100) / 100.0f;
            for (size_t i = 0; i < segs.size(); ++i) {
                if (std::hypot(segs[i].p3.x - segs[i].p0.x, segs[i].p3.y - segs[i].p0.y) < minimum) continue;
                const auto mid = cubic_midpoint(segs[i]);
                if (std::hypot(static_cast<double>(p.x) - mid.x, static_cast<double>(p.y) - mid.y) <= tol) {
                    if (index) *index = i;
                    return EndpointHandle::CurveInsert;
                }
            }
        }
    } else if (mark.tool == Tool::Number && mark.to != mark.from) {
        if (std::hypot(p.x - mark.to.x, p.y - mark.to.y) <= tol) return EndpointHandle::To;
    } else if (mark.tool == Tool::Text && mark.callout_tail) {
        if (std::hypot(p.x - mark.callout_tail->x, p.y - mark.callout_tail->y) <= tol) return EndpointHandle::TextTail;
    }
    return EndpointHandle::None;
}

void Overlay::act(Item item, bool from_toolbar) {
    if (!tools_.enabled(item)) return;
    if (is_barcode_item(item)) { activate_barcode(item); return; }
    if (const int preset = stroke_preset(item)) {
        adjust_thickness(preset - tools_.thickness);
        return;
    }
    const auto icon = tools_.displayed_tool(item);
    if (const auto tool = tool_for(icon)) {
        crop_before_.reset();
        const bool variant = from_toolbar && icon == item && tool_group(*tool).has_value();
        switch_tool(!variant && tools_.active == *tool ? Tool::Select : *tool);
        return;
    }
    if (item >= Item::Color0 && item <= Item::Black) {
        if (tools_.eyedropper) escape_inspection();
        tools_.selected_color = annotation_swatch(item);
        change_style(StyleField::Color);
    } else {
        switch (item) {
        case Item::MoveToolbar: position_toolbar({}); return;
        case Item::Undo:
            if (polyline_.active()) { undo_vertex(); return; }
            document_.undo(); select_mark({}); annotation_changed(); return;
        case Item::Redo: document_.redo(); select_mark({}); annotation_changed(); return;
        case Item::ClearAnnotations:
            finish_polyline(false, true);
            document_.clear();
            select_mark({});
            annotation_changed();
            return;
        case Item::Pin: finish(editing_pin_ && !embedded_ ? Output::Apply : Output::Pin); return;
        case Item::Shelve: finish(Output::Shelve); return;
        case Item::Copy: finish(editing_pin_ ? Output::Apply : Output::Copy); return;
        case Item::Apply: finish(Output::Apply); return;
        case Item::Clipboard: finish(Output::Copy); return;
        case Item::Crop:
            if (crop_before_) crop_before_.reset();
            else {
                crop_before_ = selection_;
                select_mark({});
                switch_tool(Tool::Select);
            }
            break;
        case Item::Rotate: finish(Output::Rotate); return;
        case Item::Flip: finish(Output::Flip); return;
        case Item::LongShot: if (!editing_pin_) finish(Output::Scroll); return;
        case Item::Record: if (!editing_pin_) finish(Output::Record); return;
        case Item::Ocr: if (!editing_pin_) finish(Output::Ocr); return;
        case Item::Formula: if (!editing_pin_) finish(Output::Formula); return;
        case Item::Translate: if (!editing_pin_) toggle_translation(down(VK_MENU)); return;
        case Item::Redact: start_redaction(); return;
        case Item::Save: finish(down(VK_SHIFT) ? Output::SaveAs : Output::Save); return;
        case Item::SaveMenu: show_save_menu(); return;
        case Item::Cancel: finish({}); return;
        case Item::MatchWindow:
            if (!selection_.empty() && !editing_pin_) {
                const auto center = handle_point(selection_, Handle::None);
                if (down(VK_MENU)) start_isolated_window(center, false);
                else {
                    const auto* candidate = selected_window_ ? selected_window_ : candidate_at(center);
                    update_selection(candidate ? candidate->bounds : window_at(center));
                    selected_window_ = candidate;
                }
            }
            return;
        case Item::Radius:
            if (regular_capture()) { toggle_radius_dialog(down(VK_MENU)); return; }
            radius_ = radius_ > 0 ? 0 : image_units(15);
            break;
        case Item::Backdrop:
            if (regular_capture()) {
                if (down(VK_MENU)) {
                    backdrop_ = BackdropStyle::None;
                    backdrop_aspect_ = BackdropAspectRatio::Auto;
                    tools_.backdrop = backdrop_;
                    announce_description();
                    invalidate(unite(selection_.inflated(dip(12, dpi())), ui_bounds()));
                } else {
                    cycle_backdrop(down(VK_SHIFT));
                }
            }
            return;
        case Item::Watermark: {
            SYSTEMTIME date{};
            GetLocalTime(&date);
            update_watermark(!tools_.watermark, prefs_.watermark, prefs_.watermark_preset, date);
            break;
        }
        case Item::Thinner: adjust_thickness(-1); return;
        case Item::Thicker: adjust_thickness(1); return;
        case Item::Thickness: return; // Arrow keys, Home and End adjust the focused slider.
        case Item::Eyedropper:
            inspection_key(CanvasAction::CopyColor, true, false);
            return;
        case Item::Capsule:
            tools_.capsule = !tools_.capsule;
            change_style(StyleField::Capsule);
            break;
        case Item::ArrowClassic:
        case Item::ArrowTapered:
        case Item::ArrowOpenV:
        case Item::ArrowDouble:
            tools_.arrow_style = static_cast<ArrowStyle>(static_cast<int>(item) - static_cast<int>(Item::ArrowClassic));
            change_style(StyleField::Arrow);
            break;
        case Item::ShapeStroke:
        case Item::ShapeDashed:
        case Item::ShapeFilled:
            tools_.shape_style = static_cast<ShapeStyle>(static_cast<int>(item) - static_cast<int>(Item::ShapeStroke));
            change_style(StyleField::Shape);
            break;
        case Item::PolylineMode:
            finish_polyline();
            tools_.polyline = !tools_.polyline;
            change_style(StyleField::Polyline);
            if (tools_.focus == item) announce_focus();
            break;
        case Item::DashedLine:
            tools_.dashed = !tools_.dashed;
            change_style(StyleField::Dashed);
            break;
        default: break;
        }
    }
    invalidate(unite(selection_, ui_bounds()));
}

bool Overlay::accepts_alt_canvas_shortcut(std::optional<CanvasAction> action) const {
    if (action == CanvasAction::Ocr || action == CanvasAction::Translate) return true;
    if (!regular_capture()) return false;
    return action == CanvasAction::MatchWindow || (action == CanvasAction::Radius && !selection_.empty());
}

bool Overlay::consume_registered_shortcut(Hotkey shortcut) {
    color_shift_pressed_.reset();
    // A registered Alt chord is delivered through WM_HOTKEY instead of WM_SYSKEYDOWN.
    const auto foreground = GetForegroundWindow();
    if (!hwnd_ || (foreground != hwnd_ && foreground != radius_dialog_) || editor_ || !screenshot_canvas() ||
        (shortcut.modifiers != MOD_ALT && shortcut.modifiers != (MOD_ALT | MOD_SHIFT)) ||
        !accepts_alt_canvas_shortcut(canvas_action(canvas_keys(), shortcut.key))) return false;
    if (!window_worker_.joinable() && !viewport_worker_.joinable()) {
        key(shortcut.key, false, shortcut.modifiers);
        refresh_inspection();
    }
    return true;
}

void Overlay::key(UINT key_code, bool repeated, std::optional<UINT> registered_modifiers) {
    selection_click_ = {};
    if (ended_) return;
    const bool control = registered_modifiers ? (*registered_modifiers & MOD_CONTROL) != 0 : down(VK_CONTROL);
    const bool shift = registered_modifiers ? (*registered_modifiers & MOD_SHIFT) != 0 : down(VK_SHIFT);
    const bool alt = registered_modifiers ? (*registered_modifiers & MOD_ALT) != 0 : down(VK_MENU);
    const auto action = canvas_action(canvas_keys(), key_code);
    // A held Enter may have just committed text or the last polyline. Never also export the canvas.
    if (key_code == VK_RETURN && repeated) return;
    if (drag_ == Drag::MoveToolbar || drag_ == Drag::Thickness || drag_ == Drag::Draw || drag_ == Drag::MoveMark ||
        drag_ == Drag::ResizeMark || drag_ == Drag::Erase) {
        // The preview is not in the document until button-up. Never submit
        // the previous image or replace the mark under the active drag.
        if (key_code == VK_ESCAPE && !repeated) cancel_drag();
        else if (!control && !alt && screenshot_canvas() && action == CanvasAction::Cancel) finish({});
        return;
    }
    if (tools_.focus == Item::Thickness && !control && !alt) {
        const int step = shift ? 3 : 1;
        switch (key_code) {
        case VK_LEFT: case VK_DOWN: adjust_thickness(-step); return;
        case VK_RIGHT: case VK_UP: adjust_thickness(step); return;
        case VK_HOME: adjust_thickness(1 - tools_.thickness); return;
        case VK_END: adjust_thickness(max_annotation_step(tools_.style_tool()) - tools_.thickness); return;
        }
    }
    if (tools_.focus == Item::MoveToolbar && !control && !alt && key_code >= VK_LEFT && key_code <= VK_DOWN) {
        const int step = dip(shift ? 1 : 8, dpi());
        Point target{layout_.main.right, layout_.main.top};
        if (key_code == VK_LEFT) target.x -= step;
        if (key_code == VK_RIGHT) target.x += step;
        if (key_code == VK_UP) target.y -= step;
        if (key_code == VK_DOWN) target.y += step;
        position_toolbar(target);
        return;
    }
    if (key_code == VK_ESCAPE) {
        if (!repeated) step_back();
        return;
    }
    if (polyline_.active()) {
        if (key_code == VK_RETURN && !tools_.focus) {
            if (!repeated) finish_polyline(true);
            return;
        }
        if ((key_code == VK_DELETE || key_code == VK_BACK) && !control && !alt) {
            undo_vertex();
            return;
        }
        if (control && key_code == 'V') finish_polyline();
    }
    if ((tools_.focus == Item::Save || tools_.focus == Item::SaveMenu) && regular_capture() &&
        (key_code == VK_APPS || (shift && key_code == VK_F10) || (!alt && !shift && !control && key_code == VK_DOWN))) {
        if (!repeated) show_save_menu();
        return;
    }
    if (tools_.in_place) {
        translation_key(key_code, action, alt);
        return;
    }
    if (!control && action == CanvasAction::Radius && regular_capture() && !selection_.empty()) {
        if (!repeated) toggle_radius_dialog(alt);
        return;
    }
    if (!control && !alt && !shift && toolbar_direction(key_code, repeated)) return;
    if (scrollable() && !control && !alt && viewport_key(key_code)) return;
    if (!control && screenshot_canvas() && !start_action_ &&
        ((shift && key_code == VK_RETURN) || (alt && action == CanvasAction::MatchWindow))) {
        const auto probe = selection_.empty() ? image_point(client_cursor(hwnd_)) : handle_point(selection_, Handle::None);
        start_isolated_window(probe, alt && key_code == VK_RETURN);
        return;
    }
    if (key_code == VK_TAB && layout_.buttons.empty() && selection_.empty() && regular_capture() && drag_ == Drag::None) {
        if (!repeated && !shift && !control && !alt && !down(VK_LWIN) && !down(VK_RWIN)) cycle_inspected_color();
        return;
    }
    if (key_code == VK_TAB && !layout_.buttons.empty()) {
        const auto focus = std::find_if(layout_.buttons.begin(), layout_.buttons.end(), [&](const ToolButton& b) { return b.item == tools_.focus; });
        const auto count = static_cast<int>(layout_.buttons.size());
        const auto position = focus == layout_.buttons.end() ? (shift ? 0 : -1) : static_cast<int>(focus - layout_.buttons.begin());
        const int direction = shift ? -1 : 1;
        for (int i = 1; i <= count; ++i) {
            const auto item = layout_.buttons[(position + direction * i + count) % count].item;
            if (tools_.enabled(item)) { set_toolbar_focus(item); break; }
        }
        return;
    }
    if (tools_.focus && is_barcode_item(*tools_.focus) && (key_code == VK_APPS || (shift && key_code == VK_F10))) {
        if (!repeated) show_barcode_menu(*tools_.focus);
        return;
    }
    if (tools_.focus == Item::Backdrop && regular_capture() && (key_code == VK_APPS || (shift && key_code == VK_F10))) {
        if (!repeated) {
            const auto frame = layout_.frame(Item::Backdrop);
            show_backdrop_menu({frame.right, frame.top});
        }
        return;
    }
    if ((key_code == VK_SPACE || key_code == VK_RETURN) && tools_.focus) {
        if (!repeated) act(*tools_.focus, true);
        return;
    }
    if (!control && !alt && screenshot_canvas()) {
        if (action == CanvasAction::Cancel) { finish({}); return; }
        if (action == CanvasAction::ToggleHints) {
            if (!repeated) {
                show_hints_ = !show_hints_.value_or(prefs_.hints);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }
    }
    if (action && !control && !alt && inspection_key(*action, shift, repeated)) return;
    if (action == CanvasAction::ToggleSnap && !control && !alt && !scrollable()) {
        if (repeated) return;
        if (auto_snap_active()) {
            remembered_snap_mode_ = snap_mode_;
            snap_mode_ = AutoSnapMode::Off;
        } else {
            snap_mode_ = remembered_snap_mode_ == AutoSnapMode::Off ? AutoSnapMode::WindowsAndControls : remembered_snap_mode_;
            snap_layer_ = snap_mode_ == AutoSnapMode::WindowsOnly ? SnapLayer::Window : SnapLayer::Control;
        }
        reset_snap();
        update_snap(cursor_);
        announce_description();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (control && !shift && !alt && key_code == 'A' && regular_capture() && drag_ == Drag::None) {
        if (repeated) return;
        if (tools_.focus) {
            tools_.focus.reset();
            announce_focus();
        }
        update_selection(frozen_->bounds(), true);
        return;
    }
    if ((key_code == VK_OEM_4 || key_code == VK_OEM_6) && selection_.empty() && auto_snap_active()) {
        cycle_snap_layer(key_code == VK_OEM_4, cursor_);
        return;
    }
    if (!control && !alt && (action == CanvasAction::CopyColor || action == CanvasAction::CopyPosition)) {
        copy_inspection(action == CanvasAction::CopyPosition);
        return;
    }
    if (selection_.empty() && !control && !shift && !alt && key_code == 'E' && regular_capture() && !last_region_.empty()) {
        if (!repeated) {
            const auto restored = intersect(last_region_, frozen_->bounds());
            if (!restored.empty()) update_selection(restored, true);
        }
        return;
    }
    if (selection_.empty() && !control && !shift && !alt && key_code == VK_RETURN && select_caliper_region()) return;
    const auto drawing = control || alt ? std::nullopt : drawing_shortcut(key_code, action, shift, screenshot_canvas());
    if (selection_.empty() && regular_capture() && drawing && drag_ == Drag::None &&
        (tentative_.empty() || prefs_.capture_tool_id != no_capture_tool)) {
        // An explicit shortcut overrides the preset for this selection. Preserve
        // quick capture of the hovered window when no preset was configured.
        if (!repeated) {
            act(*drawing);
            announce_description();
        }
        return;
    }
    const bool pre_selection_quick_lock = selection_.empty() && !tentative_.empty() && !control && !editing_pin_ && (
        key_code == VK_RETURN || drawing ||
        (action && (*action == CanvasAction::Translate || (!alt && (
            *action == CanvasAction::Save || *action == CanvasAction::Pin || *action == CanvasAction::Ocr ||
            *action == CanvasAction::Scroll || *action == CanvasAction::Record ||
            *action == CanvasAction::Watermark || *action == CanvasAction::Radius)))));
    if (pre_selection_quick_lock)
        update_selection(snap_at(cursor_, true));
    if (selection_.empty() && regular_capture() && !control && !alt && drag_ == Drag::None &&
        key_code >= VK_LEFT && key_code <= VK_DOWN && GetForegroundWindow() == hwnd_) {
        const int step = shift ? 5 : 1;
        auto point = client_cursor(hwnd_);
        if (key_code == VK_LEFT) point.x -= step;
        if (key_code == VK_RIGHT) point.x += step;
        if (key_code == VK_UP) point.y -= step;
        if (key_code == VK_DOWN) point.y += step;
        point.x = std::clamp(point.x, 0, frozen_->width() - 1);
        point.y = std::clamp(point.y, 0, frozen_->height() - 1);
        const auto screen = global(point);
        if (MonitorFromPoint({screen.x, screen.y}, MONITOR_DEFAULTTONULL) && SetCursorPos(screen.x, screen.y)) {
            pointer_on_canvas_ = true;
            move(client_cursor(hwnd_));
        }
        return;
    }
    if (selection_.empty()) return;
    if (!control && !alt && !start_action_ && !crop_before_ && drag_ == Drag::None) {
        const int step = shift ? 3 : 1;
        switch (key_code) {
        case VK_OEM_4: case VK_OEM_MINUS: adjust_thickness(-step); return;
        case VK_OEM_6: case VK_OEM_PLUS: adjust_thickness(step); return;
        }
    }
    if (key_code >= VK_LEFT && key_code <= VK_DOWN) {
        if (selected_ && *selected_ < document_.marks().size() && !control && !alt && !crop_before_ && !cropping_pin_) {
            const int step = image_units(shift ? 5 : 1);
            Point delta{};
            if (key_code == VK_LEFT) delta.x = -step;
            if (key_code == VK_RIGHT) delta.x = step;
            if (key_code == VK_UP) delta.y = -step;
            if (key_code == VK_DOWN) delta.y = step;
            document_.replace(*selected_, document_.marks()[*selected_]->moved(delta));
            annotation_changed();
            return;
        }
        if (!editing_pin_ || cropping_pin_ || crop_before_) {
            Point delta{};
            const int amount = shift ? 10 : 1;
            if (key_code == VK_LEFT) delta.x = -amount;
            if (key_code == VK_RIGHT) delta.x = amount;
            if (key_code == VK_UP) delta.y = -amount;
            if (key_code == VK_DOWN) delta.y = amount;
            if (control) {
                const auto edge = key_code == VK_LEFT || key_code == VK_RIGHT ? Handle::E : Handle::S;
                update_selection(resize(selection_, edge, {selection_.right + delta.x, selection_.bottom + delta.y}, frozen_->bounds()));
            } else update_selection(move_inside(selection_, delta, frozen_->bounds()));
            return;
        }
        if (!selected_ && !control && !alt && tools_.active != Tool::Select &&
            tools_.active != Tool::Eraser && tools_.active != Tool::Spotlight) {
            adjust_thickness((key_code == VK_UP || key_code == VK_RIGHT ? 1 : -1) * (shift ? 3 : 1));
            return;
        }
    }
    if (control) {
        if (key_code == 'Z') act(shift ? Item::Redo : Item::Undo);
        else if (key_code == 'Y') act(Item::Redo);
        else if (shift && !alt && (key_code == VK_DELETE || key_code == VK_BACK) && drag_ == Drag::None) {
            if (!repeated) act(Item::ClearAnnotations);
        } else if (key_code == 'S' && !embedded_.source) finish(shift ? Output::SaveAs : Output::Save);
        else if (key_code == 'C') {
            const ULONGLONG now = GetTickCount64();
            const bool injected = last_c_injected_ && now >= last_c_event_ms_ && (now - last_c_event_ms_ <= 150);
            if (!shift && !alt && copy_guard_.should_ignore_copy(now, injected)) return;
            if (shift && !alt && !embedded_.source) finish(Output::CopyWithPath);
            else if (selected_) copied_mark_ = *document_.marks()[*selected_];
            else if (!embedded_.source) finish(Output::Copy);
        } else if ((key_code == 'V' && copied_mark_) || (key_code == 'D' && selected_)) {
            auto mark = key_code == 'V' ? *copied_mark_ : *document_.marks()[*selected_];
            if (mark.tool == Tool::Number) mark.number = document_.next_number();
            document_.push(mark.moved({image_units(8), image_units(8)}));
            select_mark(document_.marks().size() - 1);
            annotation_changed();
        } else if ((key_code == VK_OEM_4 || key_code == VK_OEM_6) && selected_) {
            if (const auto next_idx = document_.reorder(*selected_, key_code == VK_OEM_6, shift)) {
                selected_ = *next_idx;
                annotation_changed();
            }
        }
        return;
    }
    if (drawing) {
        if (!repeated) act(*drawing);
        return;
    }
    if (!alt || key_code == VK_RETURN) {
        switch (key_code) {
        case VK_RETURN:
            if (crop_before_) act(Item::Crop);
            else if (start_action_) confirm_start_action(alt);
            else finish(editing_pin_ ? Output::Apply : tools_.pin_on_enter ? Output::Pin : Output::Copy);
            return;
        case '0': switch_tool(Tool::Select); return;
        case VK_DELETE: case VK_BACK:
            if (selected_) {
                document_.remove(*selected_);
                select_mark({});
                annotation_changed();
            }
            return;
        }
    }
    if (!action || (alt && *action != CanvasAction::Translate && *action != CanvasAction::Ocr &&
        *action != CanvasAction::MatchWindow && *action != CanvasAction::Watermark))
        return;
    switch (*action) {
    case CanvasAction::Copy: if (!embedded_.source) finish(Output::Copy); break;
    case CanvasAction::Save: if (!embedded_.source) act(Item::Save); break;
    case CanvasAction::Pin: if (!embedded_.source) act(Item::Pin); break;
    case CanvasAction::Ocr:
        if (!editing_pin_) finish(shift ? Output::Formula : Output::Ocr, alt);
        break;
    case CanvasAction::Translate:
        if (!editing_pin_ && tools_.enabled(Item::Translate)) toggle_translation(alt);
        break;
    case CanvasAction::Scroll: act(Item::LongShot); break;
    case CanvasAction::Record: act(Item::Record); break;
    case CanvasAction::Rectangle: if (embedded_) act(Item::Rotate); break;
    case CanvasAction::Eraser: act(Item::Eraser); break;
    case CanvasAction::Capsule:
        if (embedded_) act(Item::Crop);
        else if (screenshot_canvas()) act(Item::Capsule);
        break;
    case CanvasAction::Radius: act(Item::Radius); break;
    case CanvasAction::Watermark:
        if (alt) {
            if (tools_.watermark) update_watermark(false, active_watermark_.text, active_watermark_.preset, SYSTEMTIME{});
        } else if (shift) edit_watermark();
        else act(Item::Watermark);
        break;
    case CanvasAction::MatchWindow: act(embedded_ ? Item::Flip : Item::MatchWindow); break;
    default: break;
    }
}

void Overlay::begin_text(Point p, std::optional<size_t> existing, std::optional<Point> callout_tail) {
    end_text(true);
    select_mark(existing);
    text_index_ = existing;
    text_origin_ = existing ? document_.marks()[*existing]->from : p;
    text_callout_tail_ = existing ? document_.marks()[*existing]->callout_tail : callout_tail;
    const uint32_t text_argb = existing ? document_.marks()[*existing]->color : tools_.selected_color;
    const bool capsule = existing ? document_.marks()[*existing]->capsule : tools_.capsule;
    const auto origin = window_point(text_origin_);
    const auto image_bounds = window_rect(frozen_->bounds());
    const auto bounds = scrollable() ? viewport_.visible : image_bounds;
    const auto content = scrollable() ? intersect(window_rect(selection_), bounds) : window_rect(selection_);
    const auto font_size = dip(annotation_text_size(tools_.thickness), dpi());
    const auto size = existing ? std::clamp(window_point({0, static_cast<int>(document_.marks()[*existing]->size)}).y - image_bounds.top,
        dip(8, dpi()), dip(72, dpi())) : font_size;
    const auto width = std::clamp(content.right - origin.x, dip(120, dpi()), dip(360, dpi()));
    const auto left = std::max(bounds.left, std::min(origin.x, bounds.right - width));
    const auto height = size + dip(14, dpi());
    const auto top = std::max(bounds.top, std::min(origin.y, bounds.bottom - height));

    const auto col = color(text_argb);
    const auto theme = UiTheme::load(prefs_.appearance, prefs_.surface_style);
    if (editor_bg_brush_) { DeleteObject(editor_bg_brush_); editor_bg_brush_ = nullptr; }
    if (capsule) {
        editor_bg_color_ = to_colorref(col);
        const float luma = 0.2126f * col.r + 0.7152f * col.g + 0.0722f * col.b;
        editor_fg_color_ = luma > 0.68f ? RGB(17, 23, 33) : RGB(255, 255, 255);
    } else {
        editor_bg_color_ = to_colorref(theme.card_bg);
        editor_fg_color_ = to_colorref(col);
        // Ensure white text remains visible on a light card background during WYSIWYG editing.
        const float luma = 0.2126f * col.r + 0.7152f * col.g + 0.0722f * col.b;
        if (!theme.dark && luma > 0.85f) editor_bg_color_ = RGB(28, 33, 44);
    }
    editor_bg_brush_ = CreateSolidBrush(editor_bg_color_);

    editor_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", existing ? document_.marks()[*existing]->text.c_str() : L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                             left, top, width, height, hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!editor_) { text_index_.reset(); text_callout_tail_.reset(); return; }
    ImmAssociateContextEx(editor_, nullptr, IACE_DEFAULT);
    if (accessibility_) accessibility_->SetHwndPropStr(editor_, msaa::client_id, CHILDID_SELF, msaa::name,
                                                     prefs_.label(L"标注文字（Enter 确认，Shift+Enter 换行）",
                                                                  L"Annotation text (Enter to commit, Shift+Enter for new line)"));
    editor_font_ = CreateFontW(-size, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(editor_, WM_SETFONT, reinterpret_cast<WPARAM>(editor_font_), TRUE);
    SendMessageW(editor_, EM_SETLIMITTEXT, 2000, 0);
    SetWindowSubclass(editor_, dispatch_edit, 1, reinterpret_cast<DWORD_PTR>(this));
    resize_text_editor();
    SetFocus(editor_);
    SendMessageW(editor_, EM_SETSEL, 0, -1);
    annotation_changed();
    if (const HIMC context = ImmGetContext(editor_)) {
        COMPOSITIONFORM composition{};
        composition.dwStyle = CFS_POINT;
        composition.ptCurrentPos = {dip(4, dpi()), height};
        ImmSetCompositionWindow(context, &composition);
        CANDIDATEFORM candidate{};
        candidate.dwStyle = CFS_EXCLUDE;
        candidate.ptCurrentPos = {dip(4, dpi()), height};
        candidate.rcArea = {0, 0, width, height};
        ImmSetCandidateWindow(context, &candidate);
        ImmReleaseContext(editor_, context);
    }
}

void Overlay::resize_text_editor() {
    if (!editor_) return;
    const int len = GetWindowTextLengthW(editor_);
    std::wstring content(static_cast<size_t>(std::max(0, len)), L'\0');
    if (len > 0) GetWindowTextW(editor_, content.data(), len + 1);
    const auto image_bounds = window_rect(frozen_->bounds());
    const auto bounds = scrollable() ? viewport_.visible : image_bounds;
    const int font_px = text_index_
        ? std::clamp(window_point({0, static_cast<int>(document_.marks()[*text_index_]->size)}).y - image_bounds.top,
                     dip(8, dpi()), dip(72, dpi()))
        : dip(annotation_text_size(tools_.thickness), dpi());
    const auto layout = graphics_.layout(content.empty() ? std::wstring_view(L"M") : std::wstring_view(content),
                                         static_cast<float>(font_px), true, static_cast<float>(std::max(dip(180, dpi()), bounds.width() - dip(24, dpi()))),
                                         static_cast<float>(std::max(dip(80, dpi()), bounds.height() - dip(24, dpi()))));
    int desired_w = dip(140, dpi());
    int desired_h = font_px + dip(14, dpi());
    if (layout) {
        DWRITE_TEXT_METRICS m{};
        if (SUCCEEDED(layout->GetMetrics(&m))) {
            desired_w = std::max(desired_w, static_cast<int>(std::ceil(m.widthIncludingTrailingWhitespace)) + dip(28, dpi()));
            desired_h = std::max(desired_h, static_cast<int>(std::ceil(m.height)) + dip(14, dpi()));
        }
    }
    if (!content.empty() && (content.back() == L'\n' || content.back() == L'\r')) {
        desired_h += font_px + dip(4, dpi());
    }
    RECT cur_raw{};
    GetWindowRect(editor_, &cur_raw);
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<LPPOINT>(&cur_raw), 2);
    const Rect cur = rect(cur_raw);
    const int max_w = std::max(dip(120, dpi()), bounds.right - cur.left);
    const int max_h = std::max(font_px + dip(14, dpi()), bounds.bottom - cur.top);
    const int final_w = std::clamp(desired_w, dip(120, dpi()), std::min(dip(560, dpi()), max_w));
    const int final_h = std::clamp(desired_h, font_px + dip(14, dpi()), std::min(dip(320, dpi()), max_h));
    if (final_w != cur.width() || final_h != cur.height()) {
        SetWindowPos(editor_, nullptr, 0, 0, final_w, final_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

LRESULT CALLBACK Overlay::dispatch_edit(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto& overlay = *reinterpret_cast<Overlay*>(data);
    if (msg == WM_IME_STARTCOMPOSITION) overlay.ime_composing_ = true;
    if (msg == WM_IME_ENDCOMPOSITION) overlay.ime_composing_ = false;
    const bool newline_mod = down(VK_SHIFT) || down(VK_MENU);
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !overlay.ime_composing_) {
        if (wp == VK_ESCAPE) {
            PostMessageW(overlay.hwnd_, finish_text, 0, 0);
            return 0;
        }
        if (wp == VK_RETURN) {
            if (newline_mod) {
                SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"\r\n"));
                overlay.resize_text_editor();
                return 0;
            }
            PostMessageW(overlay.hwnd_, finish_text, 1, 0);
            return 0;
        }
    }
    if ((msg == WM_CHAR || msg == WM_SYSCHAR) && !overlay.ime_composing_) {
        if (wp == VK_ESCAPE || wp == VK_RETURN) return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

void Overlay::end_text(bool accept) {
    if (!editor_) return;
    const auto control = editor_;
    editor_ = nullptr;
    const int len = GetWindowTextLengthW(control);
    std::wstring text(static_cast<size_t>(std::max(0, len)), L'\0');
    if (len > 0) GetWindowTextW(control, text.data(), len + 1);
    if (accessibility_) accessibility_->ClearHwndProps(control, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
    DestroyWindow(control);
    if (editor_font_) DeleteObject(editor_font_);
    editor_font_ = nullptr;
    if (editor_bg_brush_) DeleteObject(editor_bg_brush_);
    editor_bg_brush_ = nullptr;
    ime_composing_ = false;
    const auto pending_tail = std::exchange(text_callout_tail_, std::nullopt);
    const auto existing = std::exchange(text_index_, std::nullopt);
    if (accept) {
        const auto first = text.find_first_not_of(L" \t\r\n\u3000");
        if (first == text.npos) {
            if (existing) document_.remove(*existing);
            select_mark({});
        } else {
            text = text.substr(first, text.find_last_not_of(L" \t\r\n\u3000") - first + 1);
            Mark mark = existing ? *document_.marks()[*existing] : new_mark(text_origin_);
            if (mark.text != text) {
                mark.text = std::move(text);
                mark.callout_tail = pending_tail;
                measure_text_mark(mark);
                if (existing) document_.replace(*existing, std::move(mark));
                else commit_mark(std::move(mark), false);
            }
            select_mark(existing.value_or(document_.marks().size() - 1));
        }
    } else select_mark(existing);
    SetFocus(hwnd_);
    annotation_changed();
}

void Overlay::pin_current_selection() {
    if (!screenshot_canvas() || ended_ || drag_ != Drag::None || window_worker_.joinable()) return;
    if (selection_.empty()) selection_ = tentative_;
    finish(Output::Pin);
}

void Overlay::finish(std::optional<Output> action, std::optional<bool> alternate, std::filesystem::path save_folder) {
    if (ended_ || (action && (selection_.empty() || viewport_worker_.joinable() || drag_ != Drag::None))) return;
    if (action && tools_.redacting) {
        set_redaction_status(prefs_.label(L"扫描中，请等遮挡完成后再操作 · Esc 取消扫描",
                                           L"Wait for masking to finish · Esc cancels the scan"));
        return;
    }
    finish_polyline(false, !action);
    redaction_worker_.request_stop();
    if (action == Output::Scroll || action == Output::Record) {
        const auto region = selection_.offset(screen_.left, screen_.top);
        const auto center = handle_point(region, Handle::None);
        const int scale = monitor_dpi(center);
        const auto work = work_area(center);
        const bool scroll = action == Output::Scroll;
        const bool fits = scroll ? !layout_long_shot(region, work, scale, false).controls.empty()
                                 : !recording_controls_bounds(region, work, scale).empty();
        if (region.width() < dip(48, scale) || region.height() < dip(scroll ? 64 : 48, scale) ||
            intersect(region, monitor_bounds(center)) != region || !fits) {
            invalid_region_ = *action;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        result_ = SelectionResult{*action, {}, region};
    } else if (action) {
        try {
            end_text(true);
            if (scrollable() || (*action == Output::Apply && editing_pin_ && !embedded_)) {
                finish_pin_output(*action);
                return;
            }
            auto watermark = active_watermark_;
            if (embedded_) {
                edit_ = AnnotationEdit{*action, {frozen_, selection_, std::move(document_), radius_,
                                                 std::move(watermark), embedded_.transformed}};
            } else {
                Image image;
                const bool for_recognition = *action == Output::Ocr || *action == Output::SilentOcr ||
                                             *action == Output::Formula || *action == Output::Translate;
                const FinishStyle style{effective_radius(), std::move(watermark)};
                if (for_recognition) {
                    // Keep existing annotations, including redactions, on the source image for recognition.
                    image = render_export(graphics_, *frozen_, selection_, document_);
                } else if (tools_.translation_ready) {
                    image = render_export(graphics_, *frozen_, selection_, document_, {});
                    if (!image.empty()) {
                        apply_translation_patches(image, translation_result_.patches);
                        if (style.radius || !style.watermark.empty())
                            image = render_export(graphics_, image, image.bounds(), Document{}, style);
                    }
                } else image = render_export(graphics_, *frozen_, selection_, document_, style);
                if (!for_recognition && regular_capture() && backdrop_ != BackdropStyle::None && !image.empty()) {
                    const int export_dpi = monitor_dpi(global(handle_point(selection_, Handle::None)));
                    auto beautified = apply_backdrop_beautifier(image, backdrop_, export_dpi, effective_radius(), backdrop_aspect_);
                    if (!beautified.image.empty()) image = std::move(beautified.image);
                }
                result_ = SelectionResult{*action, std::move(image), selection_.offset(screen_.left, screen_.top),
                                          alternate.value_or(down(VK_MENU))};
                if (*action == Output::Save) result_->save_folder = std::move(save_folder);
                if (*action == Output::Translate && tools_.in_place && !translation_pending_ &&
                    translation_result_.service.status == TranslateStatus::Complete && !translation_result_.text.empty()) {
                    result_->translation = ScreenshotTranslationReview{std::move(translation_result_.source),
                        std::move(translation_result_.text), translation_service_, std::move(translation_service_name_), target_language_, target_style_};
                }
            }
        } catch (...) {
            result_ = SelectionResult{*action, {}, {}};
        }
    }
    dismiss();
}

void Overlay::dismiss() {
    ended_ = true;
    remove_copy_guard();
    if (radius_dialog_) close_radius_dialog();
    else remember_radius_percent();
    viewport_worker_.request_stop();
    reset_snap();
    redaction_worker_.request_stop();
    translation_worker_.request_stop();
    window_worker_.request_stop();
    clear_barcode_scan();
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (screenshot_canvas()) {
        // Another capture can begin as soon as this selection closes.
        const BOOL disable = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
    }
    ShowWindow(hwnd_, SW_HIDE);
    PostMessageW(host_, overlay_done, 0, reinterpret_cast<LPARAM>(hwnd_));
}

} // namespace wsnip::win
