#include "win/pin.hpp"
#include "win/pin_layout.hpp"
#include "core/recording.hpp"
#include "win/file_clipboard.hpp"
#include "win/image_clipboard.hpp"
#include "win/messages.hpp"
#include "win/selection_view.hpp"

#include <imm.h>
#include <windowsx.h>
#include <cmath>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto class_name = L"WSnip.Pin";

bool has_alpha(const Image& image) {
    return std::ranges::any_of(image.pixels(), [](uint32_t pixel) { return (pixel >> 24) != 255u; });
}

double pointer_distance(Point a, Point b) {
    return std::hypot(static_cast<double>(a.x) - b.x, static_cast<double>(a.y) - b.y);
}

HCURSOR cursor_for(Handle handle) {
    switch (handle) {
    case Handle::NW: case Handle::SE: return LoadCursorW(nullptr, IDC_SIZENWSE);
    case Handle::NE: case Handle::SW: return LoadCursorW(nullptr, IDC_SIZENESW);
    case Handle::N: case Handle::S: return LoadCursorW(nullptr, IDC_SIZENS);
    case Handle::W: case Handle::E: return LoadCursorW(nullptr, IDC_SIZEWE);
    default: return LoadCursorW(nullptr, IDC_SIZEALL);
    }
}

bool prepare_preview(WindowSurface& surface, const Graphics& graphics, HWND window, const Image& image) {
    if (!surface.open(graphics, window, {}, false)) return false;
    if (surface.bitmap) return true;
    const int limit = static_cast<int>(surface.target->GetMaximumBitmapSize());
    const int largest = std::max(image.width(), image.height());
    if (image.empty() || limit <= 0) return false;
    if (largest <= limit) {
        surface.bitmap = make_bitmap(*surface.target.Get(), image);
        if (surface.bitmap) return true;
    }
    // Long screenshots can exceed the GPU's texture size. Only the pin's display
    // is downsampled. Save and copy keep the original pixel buffer.
    const double scale = std::min(limit, 4096) / static_cast<double>(std::max(largest, 1));
    const int w = std::max(1, static_cast<int>(image.width() * std::min(scale, 0.5)));
    const int h = std::max(1, static_cast<int>(image.height() * std::min(scale, 0.5)));
    Image preview(w, h);
    for (int y = 0; y < h; ++y) {
        const auto* src = image.row(static_cast<int>(static_cast<int64_t>(y) * image.height() / h));
        auto* dst = preview.row(y);
        for (int x = 0; x < w; ++x) dst[x] = src[static_cast<int>(static_cast<int64_t>(x) * image.width() / w)];
    }
    surface.bitmap = make_bitmap(*surface.target.Get(), preview);
    return surface.bitmap != nullptr;
}

Rect size_from_anchor(Rect original, int w, int h, Point anchor, Handle grip) {
    int left = anchor.x - w / 2;
    int top = anchor.y - h / 2;
    if (grip == Handle::NW || grip == Handle::W || grip == Handle::SW) left = original.right - w;
    else if (grip == Handle::NE || grip == Handle::E || grip == Handle::SE) left = original.left;
    if (grip == Handle::NW || grip == Handle::N || grip == Handle::NE) top = original.bottom - h;
    else if (grip == Handle::SW || grip == Handle::S || grip == Handle::SE) top = original.top;
    return {left, top, left + w, top + h};
}

struct Snap {
    HWND active;
    Rect proposal;
    int threshold;
    Point offset{};

    void against(Rect other, bool inside) {
        const auto consider = [&](int delta, int& best) {
            if (std::abs(delta) <= threshold && std::abs(delta) < std::abs(best)) best = delta;
        };
        const bool overlaps_y = proposal.top < other.bottom && proposal.bottom > other.top;
        const bool overlaps_x = proposal.left < other.right && proposal.right > other.left;
        if (overlaps_y || inside) {
            consider(other.left - proposal.left, offset.x);
            consider(other.right - proposal.right, offset.x);
            if (!inside) {
                consider(other.right - proposal.left, offset.x);
                consider(other.left - proposal.right, offset.x);
            }
        }
        if (overlaps_x || inside) {
            consider(other.top - proposal.top, offset.y);
            consider(other.bottom - proposal.bottom, offset.y);
            if (!inside) {
                consider(other.bottom - proposal.top, offset.y);
                consider(other.top - proposal.bottom, offset.y);
            }
        }
    }
};

BOOL CALLBACK snap_pins(HWND hwnd, LPARAM value) {
    auto& snap = *reinterpret_cast<Snap*>(value);
    if (snap.active == hwnd || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t name[32]{};
    if (!GetClassNameW(hwnd, name, static_cast<int>(std::size(name))) || wcscmp(name, class_name)) return TRUE;
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    RECT frame{};
    if (GetWindowRect(hwnd, &frame)) snap.against(rect(frame), false);
    return TRUE;
}
} // namespace

Pin::Pin(HWND host, Image image, const Preferences& preferences, Saved saved, CopyImage copy_image, GlowChanged glow_changed)
    : host_(host), image_(std::make_shared<const Image>(std::move(image))), prefs_(preferences), saved_(std::move(saved)),
      copy_image_(std::move(copy_image)), glow_changed_(std::move(glow_changed)), glow_percent_(preferences.pin_glow_percent) {}

Pin::~Pin() {
    closed_ = true;
    hide_tools();
    glow_.reset();
    reset_text();
    if (hwnd_) DestroyWindow(hwnd_);
}

bool Pin::open(Rect captured, std::optional<int> source_dpi, std::optional<CenterOnMonitor> centered) {
    if (image_->empty() || !graphics_.open()) return false;
    source_dpi_ = source_dpi ? *source_dpi : capture_dpi(captured);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = class_name;
    cls.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    RegisterClassExW(&cls);
    const auto anchor = centered ? centered->anchor : (captured.empty() ? screen_cursor() : handle_point(captured, Handle::None));
    auto area = work_area(anchor);
    if (area.empty()) area = desktop_bounds();
    if (area.empty()) return false;
    const int dpi = monitor_dpi(anchor);
    const auto original = pin_original_size({image_->width(), image_->height()}, source_dpi_, dpi);
    const bool fit = captured.empty() || original.x > area.width() - dip(24, dpi) || original.y > area.height() - dip(48, dpi);
    const auto fitted = fitted_pin_frame(original, area, dpi);
    const int w = fit ? fitted.width() : original.x;
    const int h = fit ? fitted.height() : original.y;
    int x = captured.left;
    int y = captured.top;
    if (captured.empty() || centered || w < original.x || h < original.y) {
        x = fitted.left + (centered ? centered->offset : 0);
        y = fitted.top + (centered ? centered->offset : 0);
    }
    const auto placed = move_inside({x, y, x + w, y + h}, {}, area);
    alpha_ = has_alpha(image());
    corner_ratio_ = alpha_ ? pin_corner_ratio(image()) : 0.0;
    const DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | (alpha_ ? WS_EX_LAYERED : 0);
    hwnd_ = CreateWindowExW(style, class_name,
                            prefs_.label(L"WSnip 桌面贴图", L"WSnip desktop pin"), WS_POPUP,
                            placed.left, placed.top, placed.width(), placed.height(), nullptr, nullptr, cls.hInstance, this);
    if (!hwnd_ || !(alpha_ ? present_alpha() : prepare_preview(surface_, graphics_, hwnd_, image()))) return false;
    // The pin uses letter shortcuts and has no text input. Annotation opens its own editor.
    ImmAssociateContextEx(hwnd_, nullptr, 0);
    show(true);
    return true;
}

void Pin::show(bool visible) {
    if (!hwnd_) return;
    if (visible) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else {
        ShowWindow(hwnd_, SW_HIDE);
        if (GetCapture() == hwnd_) ReleaseCapture();
        hide_tools();
        reset_text();
        glow_.reset();
        tracking_tools_ = false;
        last_blank_click_ = {};
        middle_press_.reset();
        surface_.reset();
    }
}

void Pin::set_passthrough(bool enabled) {
    if (!hwnd_) return;
    if (enabled && !passthrough_) {
        if (GetCapture() == hwnd_) ReleaseCapture();
        hide_tools();
        reset_text();
        tracking_tools_ = false;
        last_blank_click_ = {};
        middle_press_.reset();
    }
    passthrough_ = enabled;
    update_window_style();
    refresh_bitmap();
    update_glow();
}

void Pin::update_window_style(bool reset_layer) {
    const auto before = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    auto style = before;
    if (alpha_ || passthrough_ || opacity_ != 255) style |= WS_EX_LAYERED;
    else style &= ~WS_EX_LAYERED;
    if (passthrough_) style |= WS_EX_TRANSPARENT;
    else style &= ~WS_EX_TRANSPARENT;
    // Changing from uniform to per-pixel opacity requires a fresh layered style.
    if (reset_layer && (before & WS_EX_LAYERED)) SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, before & ~WS_EX_LAYERED);
    if (style != before || reset_layer) {
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, style);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
    }
    if (!alpha_ && (style & WS_EX_LAYERED))
        SetLayeredWindowAttributes(hwnd_, 0, static_cast<BYTE>(opacity_), LWA_ALPHA);
}

AnnotationCanvas Pin::annotation_canvas() const {
    if (annotations_) return *annotations_;
    return {image_, image_->bounds(), {}, 0, {}};
}

size_t Pin::retained_pixel_bytes() const {
    const auto base_bytes = annotations_ && annotations_->base != image_ ? annotations_->base->pixels().size_bytes() : 0;
    return image_->pixels().size_bytes() + base_bytes;
}

void Pin::apply_annotations(AnnotationCanvas canvas, Image rendered) {
    // A clean canvas can share its base with the displayed image and still carry undo/redo history.
    auto next = rendered.empty() ? canvas.base : std::make_shared<const Image>(std::move(rendered));
    if (next != canvas.base || canvas.document.can_undo() || canvas.document.can_redo()) annotations_ = std::move(canvas);
    else annotations_.reset();
    replace_image(std::move(next));
}

void Pin::apply_crop(Image image, Rect source_region) {
    const auto frame = cropped_pin_frame(capture_bounds(), {image_->width(), image_->height()}, source_region);
    apply(std::move(image), frame);
}

void Pin::apply(Image image, std::optional<Rect> screen_frame) {
    if (image.empty() || !hwnd_) return;
    auto next = std::make_shared<const Image>(std::move(image));
    annotations_.reset();
    replace_image(std::move(next), screen_frame);
}

void Pin::replace_image(std::shared_ptr<const Image> next, std::optional<Rect> screen_frame) {
    if (image_ == next) return;
    reset_text();
    image_ = std::move(next);
    const auto alpha = has_alpha(this->image());
    corner_ratio_ = alpha ? pin_corner_ratio(this->image()) : 0.0;
    if (alpha != alpha_) {
        alpha_ = alpha;
        update_window_style(true);
    }
    if (screen_frame && !screen_frame->empty()) {
        SetWindowPos(hwnd_, nullptr, screen_frame->left, screen_frame->top, screen_frame->width(), screen_frame->height(),
                     SWP_NOACTIVATE | SWP_NOZORDER);
    }
    refresh_bitmap();
    update_glow();
}

LRESULT CALLBACK Pin::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto instance = static_cast<Pin*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
        instance->hwnd_ = hwnd;
    }
    auto* pin = reinterpret_cast<Pin*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!pin) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        pin->reset_text();
        pin->glow_.reset();
        pin->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try {
        return pin->message(msg, wp, lp);
    } catch (...) {
        pin->close();
        return msg == WM_NCCREATE ? FALSE : 0;
    }
}

LRESULT CALLBACK Pin::dispatch_resize_band(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    const auto owner = GetWindow(window, GW_OWNER);
    auto* pin = reinterpret_cast<Pin*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
    if (!pin) return DefWindowProcW(window, msg, wp, lp);
    if (msg == WM_NCDESTROY && pin->hovered_resize_band_ == window) pin->hovered_resize_band_ = nullptr;
    try {
        switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_NCHITTEST: return pin->passthrough_ || pin->closed_ ? HTTRANSPARENT : HTCLIENT;
        case WM_SETCURSOR:
            SetCursor(cursor_for(pin->resize_grip(pin->capture_bounds(), screen_cursor())));
            return TRUE;
        case WM_MOUSEMOVE:
            if (pin->hovered_resize_band_ != window) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, window, 0};
                if (TrackMouseEvent(&tracking)) pin->hovered_resize_band_ = window;
                pin->show_tools();
                pin->update_glow();
            }
            return 0;
        case WM_MOUSELEAVE:
            if (pin->hovered_resize_band_ == window) {
                pin->hovered_resize_band_ = nullptr;
                pin->defer_hiding_tools();
                if (!pin->toolbar_) pin->update_glow();
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const auto frame = pin->capture_bounds();
            const auto cursor = screen_cursor();
            const auto grip = pin->resize_grip(frame, cursor);
            if (grip == Handle::None || pin->passthrough_ || pin->closed_) return 0;
            pin->hide_tools();
            pin->anchor_ = cursor;
            pin->start_ = frame;
            pin->grip_ = grip;
            pin->last_blank_click_ = {};
            pin->begin_move_or_resize();
            return 0;
        }
        case WM_MOUSEWHEEL: case WM_CONTEXTMENU:
            return SendMessageW(owner, msg, wp, lp);
        }
    } catch (...) {
        pin->close();
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

LRESULT Pin::message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NCHITTEST: if (passthrough_) return HTTRANSPARENT; break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_SIZE: if (alpha_ || surface_.target) InvalidateRect(hwnd_, nullptr, FALSE); return 0;
    case WM_WINDOWPOSCHANGED: {
        const auto* position = reinterpret_cast<const WINDOWPOS*>(lp);
        if (toolbar_) place_tools();
        const bool moved_or_resized = (position->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE);
        if (moved_or_resized) last_blank_click_ = {};
        if (moved_or_resized || (position->flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW))) update_glow();
        break;
    }
    case WM_ACTIVATE: case WM_DPICHANGED: case WM_SYSCOLORCHANGE: case WM_SETTINGCHANGE:
        update_glow();
        break;
    case WM_TIMER:
        if (wp == hide_tools_timer) { check_tools_pointer(); return 0; }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            const auto frame = capture_bounds();
            const auto pointer = screen_cursor();
            const auto handle = drag_ == Drag::Move ? grip_ : resize_grip(frame, pointer);
            const bool over_text = handle == Handle::None && GetKeyState(VK_MENU) >= 0 && GetKeyState(VK_CONTROL) >= 0 &&
                text_hit({pointer.x - frame.left, pointer.y - frame.top}).has_value();
            SetCursor(drag_ == Drag::Text || (drag_ == Drag::None && over_text) ? LoadCursorW(nullptr, IDC_IBEAM) : cursor_for(handle));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        if (passthrough_ || closed_) return 0;
        hide_tools();
        anchor_ = screen_cursor();
        middle_press_.reset();
        if (wp & MK_CONTROL) {
            last_blank_click_ = {};
            clear_text_selection();
            drag_ = Drag::Png;
            SetCapture(hwnd_);
            return 0;
        }
        start_ = capture_bounds();
        grip_ = resize_grip(start_, anchor_);
        const Point client{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        note_blank_press(client, anchor_, wp);
        if (grip_ == Handle::None && GetKeyState(VK_MENU) >= 0) {
            if (const auto word = text_hit(client)) {
                drag_ = Drag::Text;
                if (!(wp & MK_SHIFT) || !text_.caret()) text_.select(*word, *word);
                else text_.extend(*word);
                focus_text();
                SetCapture(hwnd_);
                text_changed(true);
                return 0;
            }
        }
        begin_move_or_resize();
        return 0;
    }
    case WM_MBUTTONDOWN:
        last_blank_click_ = {};
        if (!passthrough_ && drag_ == Drag::None) middle_press_ = screen_cursor();
        return 0;
    case WM_MBUTTONUP:
        if (const auto start = std::exchange(middle_press_, {}); start && !passthrough_ &&
            pointer_distance(*start, screen_cursor()) < dip(6, static_cast<int>(GetDpiForWindow(hwnd_)))) close();
        return 0;
    case WM_MOUSEHOVER:
        text_hover_tracking_ = false;
        if (drag_ == Drag::None) start_text_scan(false);
        return 0;
    case WM_MOUSELEAVE:
        tracking_tools_ = false;
        middle_press_.reset();
        defer_hiding_tools();
        text_hover_tracking_ = false;
        if (text_job_ && !text_select_all_) cancel_text_scan();
        if (!toolbar_) update_glow();
        return 0;
    case text_ready: finish_text_scan(wp); return 0;
    case WM_MOUSEMOVE:
        if (drag_ == Drag::Text) {
            if (const auto word = text_hit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true); word && text_.extend(*word))
                text_changed(false);
        } else if (drag_ == Drag::Move) {
            const auto cursor = screen_cursor();
            if (blank_press_ && pointer_distance(anchor_, cursor) >= dip(4, static_cast<int>(GetDpiForWindow(hwnd_)))) {
                blank_press_ = false;
                close_on_release_ = false;
            }
            if (!blank_press_) drag_to(cursor);
        }
        else if (drag_ == Drag::Png) {
            const auto cursor = screen_cursor();
            const auto dpi = GetDpiForWindow(hwnd_);
            if (std::abs(cursor.x - anchor_.x) >= GetSystemMetricsForDpi(SM_CXDRAG, dpi) ||
                std::abs(cursor.y - anchor_.y) >= GetSystemMetricsForDpi(SM_CYDRAG, dpi)) begin_png_drag();
        } else {
            show_tools();
            track_text_hover();
        }
        return 0;
    case WM_LBUTTONUP:
        if (drag_ == Drag::Move) {
            const auto cursor = screen_cursor();
            if (blank_press_ && pointer_distance(anchor_, cursor) < dip(4, static_cast<int>(GetDpiForWindow(hwnd_)))) {
                if (close_on_release_) { close(); return 0; }
                last_blank_click_ = {anchor_, GetTickCount64()};
            } else drag_to(cursor);
        } else if (drag_ == Drag::Text) {
            if (const auto word = text_hit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true)) text_.extend(*word);
            text_changed(true);
        }
        drag_ = Drag::None;
        if (GetCapture() == hwnd_) ReleaseCapture();
        update_glow();
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == hwnd_) ReleaseCapture();
        [[fallthrough]];
    case WM_CAPTURECHANGED:
        drag_ = Drag::None;
        blank_press_ = false;
        close_on_release_ = false;
        middle_press_.reset();
        update_glow();
        return 0;
    case WM_MOUSEWHEEL: zoom(GET_WHEEL_DELTA_WPARAM(wp), screen_cursor()); return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_F10 && !(lp & (1L << 29))) { show_tools(true); return 0; }
        break;
    case WM_KEYDOWN:
        if (wp == VK_F10) { show_tools(true); return 0; }
        if (handle_text_key(wp)) return 0;
        if (handle_action_key(wp, lp)) return 0;
        break;
    case WM_CONTEXTMENU: {
        const Point requested{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        menu(requested == Point{-1, -1} ? handle_point(capture_bounds(), Handle::None) : requested);
        return 0;
    }
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void Pin::note_blank_press(Point client, Point screen, WPARAM flags) {
    const auto previous = std::exchange(last_blank_click_, {});
    blank_press_ = false;
    close_on_release_ = false;
    if (grip_ != Handle::None || (flags & MK_SHIFT)) return;
    const auto dpi = static_cast<int>(GetDpiForWindow(hwnd_));
    if (GetKeyState(VK_MENU) >= 0) {
        if (!text_scan_attempted_ || text_language_ != prefs_.ocr_language) {
            start_text_scan(false);
            return;
        }
        if (text_.caret() || text_select_all_ || near_text(client, dip(6, dpi))) return;
    }
    blank_press_ = true;
    close_on_release_ = previous.released_at && GetTickCount64() - previous.released_at <= GetDoubleClickTime() &&
        pointer_distance(previous.point, screen) <= dip(8, dpi);
}

Handle Pin::resize_grip(Rect frame, Point pointer) const {
    const int dpi = static_cast<int>(GetDpiForWindow(hwnd_));
    return pin_resize_grip(frame, pointer, dpi > 0 ? dpi : 96, corner_ratio_);
}

void Pin::paint() {
    PAINTSTRUCT paint{};
    BeginPaint(hwnd_, &paint);
    if (alpha_) present_alpha();
    else if (prepare_preview(surface_, graphics_, hwnd_, image())) {
        RECT client{};
        GetClientRect(hwnd_, &client);
        auto& target = *surface_.target.Get();
        const auto content = rect(client);
        target.BeginDraw();
        const auto dest = box(content);
        target.DrawBitmap(surface_.bitmap.Get(), &dest, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        paint_text(target, content);
        if (FAILED(target.EndDraw())) {
            surface_.reset();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    EndPaint(hwnd_, &paint);
}

bool Pin::present_alpha() {
    RECT client{};
    if (!GetClientRect(hwnd_, &client)) return false;
    const auto frame = rect(client);
    BgraDib layer;
    if (!layer.resize({frame.width(), frame.height()})) return false;

    const Point view_size{frame.width(), frame.height()};
    Image preview;
    const Image* source = image_.get();
    if (view_size != Point{image_->width(), image_->height()}) {
        preview = scale_recording_frame(image(), view_size);
        if (preview.empty()) return false;
        source = &preview;
    }
    std::ranges::copy(source->pixels(), layer.pixels());
    paint_text(layer, view_size.x, frame);
    SIZE size{frame.width(), frame.height()};
    POINT from{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(opacity_), AC_SRC_ALPHA};
    return UpdateLayeredWindow(hwnd_, nullptr, nullptr, &size, layer.dc(), &from, 0, &blend, ULW_ALPHA) != FALSE;
}

void Pin::update_glow() {
    if (closed_ || !hwnd_ || !IsWindowVisible(hwnd_)) { glow_.reset(); return; }
    const bool active = tracking_tools_ || hovered_resize_band_ || toolbar_ || drag_ != Drag::None || GetForegroundWindow() == hwnd_;
    const auto mode = passthrough_ ? PinGlow::Mode::Passthrough : active ? PinGlow::Mode::Active : PinGlow::Mode::Idle;
    const int dpi = static_cast<int>(GetDpiForWindow(hwnd_));
    glow_.update(hwnd_, capture_bounds(), dpi > 0 ? dpi : 96, corner_ratio_, mode, glow_percent_, static_cast<BYTE>(opacity_));
}

void Pin::reload_glow_preference() {
    glow_percent_ = prefs_.pin_glow_percent;
    update_glow();
}

void Pin::set_glow_percent(int value) {
    value = std::clamp(value, 0, 100);
    if (glow_percent_ == value) return;
    glow_percent_ = value;
    update_glow();
    if (glow_changed_) glow_changed_(value);
}

Rect Pin::capture_bounds() const {
    RECT frame{};
    GetWindowRect(hwnd_, &frame);
    return rect(frame);
}

void Pin::refresh_bitmap() {
    surface_.reset();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Pin::begin_png_drag() {
    ComPtr<IDataObject> image;
    const auto prepared = make_image_clipboard_data(this->image(), image);
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    // A target may pump messages during the drop. The offer owns the source pixels.
    if (FAILED(prepared) || FAILED(drag_copy(*image.Get()))) MessageBeep(MB_ICONWARNING);
}

void Pin::menu(Point screen) {
    hide_tools();
    last_blank_click_ = {};
    const HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto add = [&](Action id, const wchar_t* zh, const wchar_t* en, UINT flags = MF_STRING) {
        AppendMenuW(menu, flags, id, prefs_.label(zh, en));
    };
    if (text_.caret()) add(CopyText, L"复制所选文字\tCtrl+C", L"Copy selected text\tCtrl+C");
    add(Copy, L"复制图片", L"Copy image");
    if (copy_image_) add(CopyPath, L"复制图片和临时 PNG 路径", L"Copy image and temporary PNG path");
    add(Save, L"保存图片\tCtrl+S", L"Save image\tCtrl+S");
    add(SaveAs, L"另存为…\tCtrl+Shift+S", L"Save as…\tCtrl+Shift+S");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Edit, L"标注…\tE", L"Annotate…\tE");
    add(Ocr, L"离线识字\tT", L"Offline OCR\tT");
    add(Translate, L"翻译图片\tY", L"Translate image\tY");
    add(SelectText, L"选择全部文字\tCtrl+A", L"Select all text\tCtrl+A");
    add(Formula, L"公式转 LaTeX", L"Formula to LaTeX");
    add(Crop, L"裁剪…\tC", L"Crop…\tC");
    add(Rotate, L"顺时针旋转\tR", L"Rotate right\tR");
    add(Flip, L"水平翻转\tH", L"Flip horizontally\tH");
    add(FitScreen, L"自适应屏幕大小", L"Fit to screen");
    add(ResetView, L"重置 100% 大小与不透明\tCtrl+0", L"Reset to 100% size and opacity\tCtrl+0");
    add(HalfOpacity, L"切换半透明对照 (55%)", L"Toggle 55% opacity", opacity_ == 140 ? MF_CHECKED : MF_STRING);
    if (const auto glow = CreatePopupMenu()) {
        AppendMenuW(glow, glow_percent_ ? MF_STRING : MF_GRAYED, GlowLess, prefs_.label(L"减弱光晕", L"Decrease glow"));
        AppendMenuW(glow, glow_percent_ == 100 ? MF_GRAYED : MF_STRING, GlowMore, prefs_.label(L"增强光晕", L"Increase glow"));
        AppendMenuW(glow, MF_STRING, GlowDefault, prefs_.label(L"恢复默认强度", L"Reset glow"));
        AppendMenuW(glow, glow_percent_ ? MF_STRING : MF_CHECKED, GlowOff, prefs_.label(L"关闭静置光晕", L"Turn off idle glow"));
        const std::wstring label = prefs_.label(L"贴图光晕", L"Pin glow");
        const auto title = label + L" (" + std::to_wstring(glow_percent_) + L"%)";
        if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(glow), title.c_str())) DestroyMenu(glow);
    }
    add(Pass, L"鼠标穿透\tP", L"Click through\tP");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(FocusTools, L"打开贴图工具栏\tF10", L"Open pin tools\tF10");
    add(Close, L"关闭贴图", L"Close pin");
    SetForegroundWindow(host_);
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, screen.x, screen.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    PostMessageW(host_, WM_NULL, 0, 0);
    if (selected) invoke(static_cast<Action>(selected));
}

bool Pin::handle_action_key(WPARAM key, LPARAM flags) {
    if (closed_ || GetKeyState(VK_MENU) < 0 || GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) return false;
    const bool control = GetKeyState(VK_CONTROL) < 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    Action action;
    if (control) {
        if (key == 'S') action = shift ? SaveAs : Save;
        else if (key == 'O' && !shift) action = Ocr;
        else if ((key == '0' || key == VK_NUMPAD0) && !shift) action = ResetView;
        else return false;
    } else if (!shift) {
        switch (key) {
        case 'E': action = Edit; break;
        case 'C': action = Crop; break;
        case 'T': action = Ocr; break;
        case 'Y': action = Translate; break;
        case 'R': action = Rotate; break;
        case 'H': action = Flip; break;
        case 'P': action = Pass; break;
        case VK_ESCAPE: action = Close; break;
        default: return false;
        }
    } else return false;
    if (!(flags & (1L << 30))) invoke(action);
    return true;
}

void Pin::invoke(Action selected) {
    const int resize_from_dpi = prefs_.save_at_100_percent ? source_dpi_ : 96;
    switch (selected) {
    case SelectText: start_text_scan(true); break;
    case CopyText: copy_selected_text(); break;
    case Copy: case CopyPath:
        if (!(copy_image_ ? copy_image_(image(), selected == CopyPath) : copy_image(hwnd_, image())))
            notify_failure(L"复制图片失败。", L"Couldn't copy the image.");
        break;
    case Save: case SaveAs: {
        std::filesystem::path path;
        const bool ok = selected == Save
            ? quick_save_image(image(), prefs_.format, prefs_.folder, prefs_.image_template, resize_from_dpi, &path)
            : save_dialog(hwnd_, image(), prefs_.folder, prefs_.format, prefs_.chinese(), prefs_.image_template, resize_from_dpi, &path);
        if (!ok)
            notify_failure(L"保存图片失败。", L"Couldn't save the image.");
        else if (saved_ && !path.empty()) saved_(*this, std::move(path));
        break;
    }
    case Edit: case Crop: PostMessageW(host_, pin_edit, selected == Crop, reinterpret_cast<LPARAM>(hwnd_)); break;
    case Ocr: PostMessageW(host_, pin_ocr, GetKeyState(VK_MENU) < 0, reinterpret_cast<LPARAM>(hwnd_)); break;
    case Formula: PostMessageW(host_, pin_formula, 0, reinterpret_cast<LPARAM>(hwnd_)); break;
    case Translate: PostMessageW(host_, pin_translate, 0, reinterpret_cast<LPARAM>(hwnd_)); break;
    case Rotate: {
        const auto before = capture_bounds();
        const auto center = handle_point(before, Handle::None);
        const int dpi = monitor_dpi(center);
        const auto original = pin_original_size({image_->height(), image_->width()}, source_dpi_, dpi);
        apply(image_->rotated_right(), rotated_pin_frame(before, original, work_area(center), dpi));
        break;
    }
    case Flip: {
        auto flipped = image();
        flipped.flip_horizontal();
        apply(std::move(flipped));
        break;
    }
    case GlowOff: set_glow_percent(0); break;
    case GlowLess: set_glow_percent(glow_percent_ - 8); break;
    case GlowMore: set_glow_percent(glow_percent_ + 8); break;
    case GlowDefault: set_glow_percent(default_pin_glow); break;
    case Pass: set_passthrough(true); break;
    case FitScreen: size_view(true); break;
    case ResetView: size_view(false); break;
    case HalfOpacity: set_opacity(opacity_ < 243 ? 255 : 140); break;
    case Close: close(); break;
    case FocusTools: show_tools(true); break;
    case MovePin: break;
    }
}

void Pin::set_opacity(int value) {
    if (value == opacity_) return;
    const bool change_layer = !alpha_ && !passthrough_ && ((value == 255) != (opacity_ == 255));
    opacity_ = value;
    update_window_style();
    if (change_layer) refresh_bitmap();
    else if (alpha_) InvalidateRect(hwnd_, nullptr, FALSE);
    update_glow();
}

void Pin::size_view(bool fit) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const int dpi = static_cast<int>(GetDpiForWindow(hwnd_));
    const auto original = pin_original_size({image_->width(), image_->height()}, source_dpi_, dpi);
    const auto frame = fit ? fitted_pin_frame(original, rect(monitor.rcWork), dpi) :
                            resize_pin_at(capture_bounds(), original, screen_cursor());
    if (frame.empty()) return;
    if (static_cast<uint64_t>(frame.width()) * frame.height() > Image::max_pixels ||
        !SetWindowPos(hwnd_, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOACTIVATE | SWP_NOZORDER)) {
        notify_failure(L"无法显示此大小的贴图。", L"Couldn't display the pin at this size.");
        return;
    }
    if (!fit) set_opacity(255);
}

void Pin::zoom(int delta, Point location) {
    if (!delta) return;
    if (GetKeyState(VK_CONTROL) & 0x8000) {
        set_opacity(std::clamp(opacity_ + (delta > 0 ? 18 : -18), 32, 255));
        return;
    }
    if (GetKeyState(VK_MENU) & 0x8000) {
        const int step = std::max(1, MulDiv(std::abs(delta), 8, WHEEL_DELTA));
        set_glow_percent(glow_percent_ + (delta > 0 ? step : -step));
        return;
    }
    const auto frame = capture_bounds();
    const double old_width = frame.width();
    const double old_height = frame.height();
    if (old_width <= 0 || old_height <= 0) return;
    const auto factor = std::pow(1.15, delta / static_cast<double>(WHEEL_DELTA));
    const auto limit = desktop_bounds();
    const auto width = std::clamp(old_width * factor, 18.0,
                                  static_cast<double>(std::max(18, limit.width() * 2)));
    const auto height = std::clamp(width * image_->height() / image_->width(), 1.0,
                                  static_cast<double>(std::max(1, limit.height() * 2)));
    const int h = static_cast<int>(std::lround(height));
    const int w = static_cast<int>(std::lround(height * image_->width() / image_->height()));
    const int x = location.x - MulDiv(location.x - frame.left, w, frame.width());
    const int y = location.y - MulDiv(location.y - frame.top, h, frame.height());
    SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
}

void Pin::begin_move_or_resize() {
    clear_text_selection();
    drag_ = Drag::Move;
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetCapture(hwnd_);
    if (GetCapture() != hwnd_) drag_ = Drag::None;
}

void Pin::drag_to(Point cursor) {
    const Point delta{cursor.x - anchor_.x, cursor.y - anchor_.y};
    if (grip_ == Handle::None) {
        auto frame = start_.offset(delta.x, delta.y);
        if (!(GetKeyState(VK_MENU) & 0x8000)) {
            const int threshold = dip(8, monitor_dpi(cursor));
            Snap snap{hwnd_, frame, threshold, {threshold + 1, threshold + 1}};
            snap.against(work_area(cursor), true);
            EnumWindows(snap_pins, reinterpret_cast<LPARAM>(&snap));
            frame = frame.offset(std::abs(snap.offset.x) <= threshold ? snap.offset.x : 0,
                                 std::abs(snap.offset.y) <= threshold ? snap.offset.y : 0);
        }
        SetWindowPos(hwnd_, nullptr, frame.left, frame.top, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
        return;
    }
    const auto edge = handle_point(start_, grip_);
    const auto end = resize(start_, grip_, {edge.x + delta.x, edge.y + delta.y}, desktop_bounds().inflated(2048));
    const auto width_scale = static_cast<double>(std::max(1, end.width())) /
                             std::max(1, start_.width());
    const auto height_scale = static_cast<double>(std::max(1, end.height())) /
                              std::max(1, start_.height());
    const auto factor = grip_ == Handle::N || grip_ == Handle::S ? height_scale :
        grip_ == Handle::E || grip_ == Handle::W ? width_scale :
        std::abs(width_scale - 1) > std::abs(height_scale - 1) ? width_scale : height_scale;
    const auto scale = std::max(18.0 / image_->width(), factor * (start_.width()) / image_->width());
    const int w = std::max(1, static_cast<int>(std::lround(image_->width() * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(image_->height() * scale)));
    const auto frame = size_from_anchor(start_, w, h, handle_point(start_, Handle::None), grip_);
    SetWindowPos(hwnd_, nullptr, frame.left, frame.top, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
}

void Pin::notify_failure(const wchar_t* zh, const wchar_t* en) { MessageBoxW(hwnd_, prefs_.label(zh, en), L"WSnip", MB_OK | MB_ICONWARNING); }

void Pin::close() {
    if (closed_) return;
    closed_ = true;
    show(false);
    PostMessageW(host_, pin_closed, 0, reinterpret_cast<LPARAM>(hwnd_));
}

} // namespace wsnip::win
