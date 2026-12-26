#include "win/quick_preview.hpp"
#include "core/recording.hpp"
#include "win/recording_thumbnail.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <cstdlib>
#include <dwmapi.h>
#include <mutex>

namespace wsnip::win {
namespace {
constexpr auto preview_class = L"WSnip.QuickPreview";
constexpr int card_width = 264;
constexpr int header_height = 32;
constexpr int thumb_height = 110;
constexpr int action_height = 40;
constexpr int card_height = header_height + thumb_height + action_height + 18;
constexpr UINT_PTR dismiss_timer = 1;
constexpr UINT media_ready = WM_APP + 1;
constexpr UINT refit = WM_APP + 2;
constexpr ULONGLONG initial_dwell = 3500, after_hover = 1600;

void track_leave(HWND window) {
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
    TrackMouseEvent(&track);
}
} // namespace

struct QuickPreview::MediaWork {
    std::filesystem::path path;
    HWND window{};
    UINT_PTR ticket{};
    std::stop_source stop;
    std::mutex mutex;
    Image thumbnail;

    static void CALLBACK read(PTP_CALLBACK_INSTANCE, void* data) {
        const std::unique_ptr<std::shared_ptr<MediaWork>> keep(static_cast<std::shared_ptr<MediaWork>*>(data));
        auto& work = **keep;
        try {
            const auto cancelled = work.stop.get_token();
            auto thumb = read_recording_thumbnail(work.path, cancelled);
            if (!thumb.empty() && !cancelled.stop_requested()) {
                std::lock_guard lock(work.mutex);
                work.thumbnail = std::move(thumb);
                PostMessageW(work.window, media_ready, work.ticket, 0);
            }
        } catch (...) { /* The file actions remain available. */ }
    }
};

Image quick_preview_thumbnail(const Image& image) noexcept try {
    if (image.empty()) return {};
    constexpr int edge = recording_thumbnail_edge;
    if (image.width() <= edge && image.height() <= edge) return image;
    const auto fit = aspect_fit_rect({0, 0, edge, edge}, {image.width(), image.height()});
    return scale_recording_frame(image, {fit.width(), fit.height()});
} catch (...) {
    return {};
}

QuickPreview::QuickPreview(const Preferences& preferences, HandleAction action)
    : preferences_(preferences), action_(std::move(action)) {}

QuickPreview::~QuickPreview() { close(); }

void QuickPreview::present(QuickPreviewItem item, Image thumbnail, Point where) noexcept try {
    close();
    if (!graphics_.open()) { close(); return; }
    item_ = std::move(item);
    thumbnail_ = std::move(thumbnail);
    where_ = where;
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = preview_class;
    cls.lpfnWndProc = dispatch;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) { close(); return; }
    const auto title = status();
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, preview_class, title.c_str(),
                             WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, nullptr, nullptr, cls.hInstance, this);
    if (!window_) { close(); return; }
    apply_window_chrome(window_, preferences_.appearance, preferences_.surface_style, SurfaceRole::FloatingPanel);
    set_excluded_from_capture(window_);
    const auto label = [&](const wchar_t* zh, const wchar_t* en) { return preferences_.label(zh, en); };
    if (!button(Action::Copy, item_.recording ? label(L"复制录屏文件", L"Copy recording file")
                                              : label(L"复制原图", L"Copy original image")) ||
        (!item_.recording && (!button(Action::Annotate, label(L"标注", L"Annotate")) ||
                             !button(Action::Pin, label(L"贴图", L"Pin")) ||
                             !button(Action::Ocr, label(L"识字", L"OCR")))) ||
        !button(Action::SaveOrReveal, item_.file.empty() ? label(L"保存", L"Save") : label(L"查看文件", L"Show file")) ||
        !button(Action::Dismiss, label(L"关闭速览卡", L"Dismiss quick preview"))) {
        close();
        return;
    }
    place();
    ShowWindow(window_, SW_SHOWNOACTIVATE);
    if (pointer_inside()) {
        const auto cursor = screen_cursor();
        track_leave(WindowFromPoint({cursor.x, cursor.y}));
    }
    dismiss_after(initial_dwell);
    if (window_ && item_.recording) load_media_thumbnail();
} catch (...) {
    close();
}

void QuickPreview::load_media_thumbnail() {
    if (!pending_media_.expired()) return;
    auto work = std::make_shared<MediaWork>();
    work->path = item_.file;
    work->window = window_;
    work->ticket = ++media_ticket_;
    const auto context = new std::shared_ptr<MediaWork>(work);
    if (!TrySubmitThreadpoolCallback(MediaWork::read, context, nullptr)) { delete context; return; }
    pending_media_ = media_ = std::move(work);
}

HWND QuickPreview::button(Action action, const wchar_t* title) {
    const auto child = CreateWindowExW(0, L"BUTTON", title, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(action)), GetModuleHandleW(nullptr), nullptr);
    if (!child || !SetWindowSubclass(child, button_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return nullptr;
    return child;
}

void QuickPreview::place() {
    const auto area = work_area(where_);
    if (area.empty()) return;
    dpi_ = monitor_dpi(where_);
    const auto u = [&](int n) { return wsnip::win::dip(n, dpi_); };
    const int gap = u(14);
    const int width = std::min(u(card_width), area.width());
    const int height = std::min(u(card_height), area.height());
    const int x = std::max(area.left, area.right - gap - width);
    const int y = std::max(area.top, area.bottom - gap - height);
    SetWindowPos(window_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
    const int margin = u(8);
    const int close_size = u(28);
    MoveWindow(GetDlgItem(window_, static_cast<int>(Action::Dismiss)), width - margin - close_size, u(3), close_size, u(26), TRUE);
    const int bottom = height - u(10);
    const int row = bottom - u(action_height);
    const int slot_width = width - margin * 2;
    MoveWindow(GetDlgItem(window_, static_cast<int>(Action::Copy)), margin, u(header_height), slot_width,
               std::max(1, row - u(header_height + 6)), TRUE);
    const auto first = item_.recording ? Action::SaveOrReveal : Action::Annotate;
    const int count = static_cast<int>(Action::SaveOrReveal) - static_cast<int>(first) + 1;
    const int spacing = u(4);
    const int buttons = slot_width - spacing * (count - 1);
    for (int index = 0; index < count; ++index) {
        const int left = buttons * index / count;
        const int right = buttons * (index + 1) / count;
        MoveWindow(GetDlgItem(window_, static_cast<int>(first) + index), margin + left + index * spacing,
                   row, right - left, bottom - row, TRUE);
    }
}

void QuickPreview::close() {
    if (media_) media_->stop.request_stop();
    media_.reset();
    if (window_) {
        KillTimer(window_, dismiss_timer);
        DestroyWindow(window_);
    }
    item_ = {};
    thumbnail_ = {};
    bitmap_.Reset();
    target_.Reset();
    graphics_ = {};
    hovered_ = nullptr;
    drag_start_.reset();
    dragging_ = false;
    deadline_ = 0;
}

void QuickPreview::focus() {
    if (!window_) return;
    SetForegroundWindow(window_);
    if (GetForegroundWindow() == window_) {
        SetFocus(GetDlgItem(window_, static_cast<int>(Action::Copy)));
        pause();
    }
}

bool QuickPreview::route(MSG& msg) {
    if (!window_ || (msg.hwnd != window_ && !IsChild(window_, msg.hwnd))) return false;
    if (msg.message == WM_KEYDOWN) {
        if (msg.wParam == VK_ESCAPE) { close(); return true; }
        if (msg.wParam == VK_RETURN && IsChild(window_, msg.hwnd)) {
            invoke(static_cast<Action>(GetDlgCtrlID(msg.hwnd)));
            return true;
        }
    }
    return IsDialogMessageW(window_, &msg) != FALSE;
}

bool QuickPreview::pointer_inside() const {
    const auto cursor = screen_cursor();
    return GetAncestor(WindowFromPoint({cursor.x, cursor.y}), GA_ROOT) == window_;
}

void QuickPreview::pause() {
    if (!deadline_) return;
    KillTimer(window_, dismiss_timer);
    deadline_ = 0;
    InvalidateRect(window_, nullptr, FALSE);
}

void QuickPreview::dismiss_after(ULONGLONG delay) {
    if (!window_ || dragging_ || GetForegroundWindow() == window_ || pointer_inside()) return;
    dwell_ = delay;
    deadline_ = GetTickCount64() + delay;
    if (!SetTimer(window_, dismiss_timer, 80, nullptr)) close();
}

void QuickPreview::invoke(Action action) {
    if (!window_) return;
    if (action == Action::Dismiss) { close(); return; }
    if (action == Action::Drag) {
        dragging_ = true;
        pause();
        try {
            auto item = item_;
            action_(action, item);
        }
        catch (...) { MessageBeep(MB_ICONWARNING); }
        dragging_ = false;
        if (window_) dismiss_after(after_hover);
        return;
    }
    try {
        if (action == Action::Copy) {
            const auto window = window_;
            auto item = item_;
            action_(action, item);
            if (window_ == window) item_.clipboard_ticket = item.clipboard_ticket;
        } else {
            auto item = std::move(item_);
            close();
            action_(action, item);
        }
    } catch (...) { MessageBeep(MB_ICONWARNING); }
}

std::wstring QuickPreview::status() const {
    const bool copied = item_.copied && (item_.recording || item_.file.empty());
    std::wstring text;
    if (item_.recording) {
        const auto extension = item_.file.extension().native();
        text = CompareStringOrdinal(extension.c_str(), -1, L".gif", -1, TRUE) == CSTR_EQUAL ? L"GIF  " : L"MP4  ";
    }
    text += copied ? preferences_.label(L"已复制", L"Copied") : preferences_.label(L"已保存", L"Saved");
    if (!item_.recording) {
        text += L"  ·  " + std::to_wstring(item_.pixels.x) + L"×" + std::to_wstring(item_.pixels.y);
    }
    return text;
}

void QuickPreview::draw(HDC dc, RECT bounds, int id, UINT state) {
    if (!target_) {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(graphics_.d2d->CreateDCRenderTarget(&properties, &target_))) return;
    }
    if (FAILED(target_->BindDC(dc, &bounds))) return;
    const auto theme = UiTheme::load(preferences_.appearance, preferences_.surface_style);
    const auto scale = [&](int n) { return wsnip::win::dip(n, dpi_); };
    const float fscale = dpi_ / 96.0f;
    const Rect area{0, 0, static_cast<int>(bounds.right - bounds.left), static_cast<int>(bounds.bottom - bounds.top)};
    const auto action = static_cast<Action>(id);
    target_->BeginDraw();
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    Painter paint(*target_.Get(), graphics_);
    if (!id) {
        target_->Clear(theme.card_bg);
        paint.border({0, 0, area.right - 1, area.bottom - 1}, theme.border_strong);
        paint.text({scale(12), scale(8)}, status(), static_cast<float>(scale(12)), theme.ink_primary, true);
        const int length = area.width() - scale(20);
        const int left = scale(10), top = area.bottom - scale(6);
        const auto now = GetTickCount64();
        const int fill = deadline_ ? static_cast<int>(length * (deadline_ > now ? deadline_ - now : 0) / dwell_) : length;
        const int bar_h = std::max(2, scale(2));
        paint.round({left, top, left + length, top + bar_h}, bar_h * 0.5f, theme.divider);
        if (fill > 0) paint.round({left, top, left + fill, top + bar_h}, bar_h * 0.5f, theme.accent);
    } else {
        target_->Clear(theme.card_bg);
        const auto control = GetDlgItem(window_, id);
        const bool focused = (state & ODS_FOCUS) != 0 || GetFocus() == control;
        const bool selected = (state & ODS_SELECTED) != 0;
        const bool hover = hovered_ == control;
        const auto background = selected ? theme.active_soft_fill
                              : hover ? theme.hover_fill
                              : (action == Action::Dismiss ? theme.card_bg : theme.control_bg);
        paint.round(area.inflated(-1), 6.0f * fscale, background);
        if (action == Action::Copy && !thumbnail_.empty()) {
            if (!bitmap_) bitmap_ = make_bitmap(*target_.Get(), thumbnail_);
            const auto fit = aspect_fit_rect(area.inflated(-scale(4)), {thumbnail_.width(), thumbnail_.height()});
            if (bitmap_ && !fit.empty()) target_->DrawBitmap(bitmap_.Get(), box(fit));
        } else {
            wchar_t text[52]{};
            GetWindowTextW(control, text, static_cast<int>(std::size(text)));
            paint.centered(area, action == Action::Dismiss ? L"×" : text,
                           static_cast<float>(scale(action == Action::Dismiss ? 18 : 12)),
                           selected ? theme.accent : theme.ink_primary, true);
        }
        if (action != Action::Dismiss || focused || hover) {
            paint.round_border(area.inflated(-1), 6.0f * fscale,
                               focused ? theme.accent : theme.border_hairline,
                               focused ? std::max(1.5f, 1.5f * fscale) : 1.0f);
        }
    }
    if (FAILED(target_->EndDraw())) { bitmap_.Reset(); target_.Reset(); }
}

LRESULT CALLBACK QuickPreview::dispatch(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto self = reinterpret_cast<QuickPreview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self || self->window_ != window) return DefWindowProcW(window, msg, wp, lp);
    try { return self->message(window, msg, wp, lp); }
    catch (...) {
        self->bitmap_.Reset();
        self->target_.Reset();
        PostMessageW(window, WM_CLOSE, 0, 0);
        return 0;
    }
}

LRESULT QuickPreview::message(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCDESTROY:
        window_ = nullptr;
        if (deadline_) KillTimer(window, dismiss_timer);
        return DefWindowProcW(window, msg, wp, lp);
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT info{};
        BeginPaint(window, &info);
        struct End { HWND window; PAINTSTRUCT& info; ~End() { EndPaint(window, &info); } } end{window, info};
        RECT bounds{};
        GetClientRect(window, &bounds);
        if (info.hdc) draw(info.hdc, bounds, 0, 0);
        return 0;
    }
    case WM_DRAWITEM:
        if (lp) {
            const auto item = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            draw(item->hDC, item->rcItem, static_cast<int>(item->CtlID), item->itemState);
        }
        return TRUE;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: track_leave(window); pause(); return 0;
    case WM_MOUSELEAVE: if (!deadline_) dismiss_after(after_hover); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) pause();
        else PostMessageW(window, WM_MOUSELEAVE, 0, 0);
        break;
    case WM_TIMER:
        if (wp != dismiss_timer || !deadline_) return 0;
        if (pointer_inside() || GetForegroundWindow() == window_) pause();
        else if (GetTickCount64() >= deadline_) close();
        else {
            RECT strip{};
            GetClientRect(window, &strip);
            strip.top = strip.bottom - dip(7, dpi_);
            InvalidateRect(window, &strip, FALSE);
        }
        return 0;
    case WM_COMMAND:
        if (lp && HIWORD(wp) == BN_CLICKED) { invoke(static_cast<Action>(LOWORD(wp))); return 0; }
        break;
    case media_ready:
        if (media_ && wp == media_->ticket) {
            {
                std::lock_guard lock(media_->mutex);
                thumbnail_ = std::move(media_->thumbnail);
            }
            bitmap_.Reset();
            media_.reset();
            InvalidateRect(GetDlgItem(window_, static_cast<int>(Action::Copy)), nullptr, FALSE);
        }
        return 0;
    case WM_CLOSE: close(); return 0;
    case WM_DPICHANGED: PostMessageW(window, refit, 0, 0); return 0;
    case refit: case WM_DISPLAYCHANGE: place(); return 0;
    case WM_SETTINGCHANGE:
        place();
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        break;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

void QuickPreview::refresh_appearance() {
    if (window_) {
        apply_window_chrome(window_, preferences_.appearance, preferences_.surface_style, SurfaceRole::FloatingPanel);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
}

LRESULT CALLBACK QuickPreview::button_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    auto& self = *reinterpret_cast<QuickPreview*>(ref);
    const bool thumb = GetDlgCtrlID(window) == static_cast<int>(Action::Copy);
    switch (msg) {
    case WM_MOUSEMOVE:
        self.pause();
        if (self.hovered_ != window) {
            if (self.hovered_) InvalidateRect(self.hovered_, nullptr, FALSE);
            self.hovered_ = window;
            InvalidateRect(window, nullptr, FALSE);
            track_leave(window);
        }
        if (thumb && self.drag_start_) {
            const auto cursor = screen_cursor();
            const auto at = *self.drag_start_;
            if (std::abs(cursor.x - at.x) >= GetSystemMetricsForDpi(SM_CXDRAG, self.dpi_) ||
                std::abs(cursor.y - at.y) >= GetSystemMetricsForDpi(SM_CYDRAG, self.dpi_)) {
                self.drag_start_.reset();
                if (GetCapture() == window) ReleaseCapture();
                self.invoke(Action::Drag);
                return 0;
            }
        }
        break;
    case WM_MOUSELEAVE:
        if (self.hovered_ == window) self.hovered_ = nullptr;
        InvalidateRect(window, nullptr, FALSE);
        self.dismiss_after(after_hover);
        break;
    case WM_LBUTTONDOWN:
        if (thumb) { SetCapture(window); self.drag_start_ = screen_cursor(); return 0; }
        break;
    case WM_LBUTTONUP:
        if (thumb) {
            const bool click = self.drag_start_.has_value() && self.pointer_inside();
            self.drag_start_.reset();
            if (GetCapture() == window) ReleaseCapture();
            if (click) SendMessageW(self.window_, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(window), BN_CLICKED), reinterpret_cast<LPARAM>(window));
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (thumb) self.drag_start_.reset();
        break;
    }
    return DefSubclassProc(window, msg, wp, lp);
}

} // namespace wsnip::win
