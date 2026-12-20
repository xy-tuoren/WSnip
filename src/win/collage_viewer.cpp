#include "win/collage_viewer.hpp"
#include "core/collage.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <dwmapi.h>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto viewer_class = L"WSnip.CollageViewer";
COLORREF rgb(D2D1_COLOR_F c) { return RGB(static_cast<BYTE>(c.r * 255), static_cast<BYTE>(c.g * 255), static_cast<BYTE>(c.b * 255)); }
} // namespace

bool CollageViewer::open(HWND owner, HWND trigger, const Preferences& prefs, const Graphics& graphics,
                         std::optional<size_t> source, size_t count) {
    if (window_ || (source && *source >= count)) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpfnWndProc = dispatch;
    cls.lpszClassName = viewer_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    owner_ = owner;
    trigger_ = trigger;
    prefs_ = &prefs;
    graphics_ = &graphics;
    source_ = source;
    count_ = count;
    RECT bounds{};
    GetWindowRect(owner, &bounds);
    const auto center = handle_point(rect(bounds), Handle::None);
    const auto desktop = work_area(center);
    dpi_ = GetDpiForWindow(owner);
    const int width = std::min(dip(900, dpi_), desktop.width());
    const int height = std::min(dip(660, dpi_), desktop.height());
    const int left = std::clamp(center.x - width / 2, desktop.left, desktop.right - width);
    const int top = std::clamp(center.y - height / 2, desktop.top, desktop.bottom - height);
    if (!CreateWindowExW(WS_EX_CONTROLPARENT, viewer_class, L"WSnip", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                         left, top, width, height, owner, nullptr, cls.hInstance, this)) return false;
    const wchar_t* captions[]{prefs.label(L"上一张", L"Previous"), prefs.label(L"下一张", L"Next"),
        prefs.label(L"适应窗口", L"Fit"), prefs.label(L"原始像素 (1:1)", L"Actual pixels (1:1)"), prefs.label(L"关闭", L"Close")};
    for (int id = Previous; id <= Close; ++id) {
        if (id <= Next && (!source_ || count_ == 1)) continue;
        if (!CreateWindowExW(0, L"BUTTON", captions[id - 1], WS_VISIBLE | WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), cls.hInstance, nullptr)) {
            close(false);
            return false;
        }
    }
    status_ = CreateWindowExW(0, L"STATIC", L"", WS_VISIBLE | WS_CHILD | SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX,
                              0, 0, 0, 0, window_, nullptr, cls.hInstance, nullptr);
    if (!status_) { close(false); return false; }
    fonts();
    layout();
    EnableWindow(owner_, FALSE);
    ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(window_);
    SendMessageW(owner_, collage_view_requested, 0, 0);
    return true;
}

void CollageViewer::loading(std::wstring_view name) {
    pixels_.reset();
    surface_.bitmap.Reset();
    view_.load({});
    failed_ = false;
    std::wstring title = prefs_->label(L"全尺寸预览", L"Full-size preview");
    if (source_) title += L" (" + std::to_wstring(*source_ + 1) + L"/" + std::to_wstring(count_) + L")";
    title += L" — ";
    title += name;
    SetWindowTextW(window_, title.c_str());
    update();
}

void CollageViewer::display(std::shared_ptr<const Image> pixels) {
    pixels_ = pixels && !pixels->empty() ? std::move(pixels) : nullptr;
    failed_ = !pixels_;
    view_.load(failed_ ? Point{} : Point{pixels_->width(), pixels_->height()});
    surface_.bitmap.Reset();
    update();
}

void CollageViewer::close(bool restore_focus) {
    if (!window_) return;
    const bool active = GetForegroundWindow() == window_;
    if (restore_focus) EnableWindow(owner_, TRUE);
    DestroyWindow(window_);
    if (restore_focus) {
        SendMessageW(owner_, collage_view_closed, 0, 0);
        if (active && IsWindowVisible(owner_)) { SetActiveWindow(owner_); SetFocus(trigger_); }
    }
}

void CollageViewer::fonts() {
    const auto font = CreateFontW(-dip(14, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (font) {
        for (auto child = GetWindow(window_, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_) DeleteObject(font_);
        font_ = font;
    }
    palette_ = Palette::load(prefs_->appearance);
    apply_window_chrome(window_, prefs_->appearance, prefs_->surface_style, SurfaceRole::Window);
}

void CollageViewer::layout() {
    if (!status_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const auto u = [&](int n) { return dip(n, dpi_); };
    const int gap = u(6), button_y = area.bottom - u(36), info_y = button_y - u(24);
    view_.resize({0, 0, static_cast<int>(area.right), info_y});
    MoveWindow(status_, 0, info_y, area.right, u(24), TRUE);
    const int first = GetDlgItem(window_, Previous) ? Previous : Fit;
    const int count = Close - first + 1;
    const int width = std::min(u(88), std::max(1, (static_cast<int>(area.right) - (count + 1) * gap - u(36)) / count));
    int x = (area.right - (count * width + (count - 1) * gap + u(36))) / 2;
    for (int id = first; id <= Close; ++id) {
        const int w = width + (id == Actual ? u(36) : 0);
        MoveWindow(GetDlgItem(window_, id), x, button_y, w, u(29), TRUE);
        x += w + gap;
    }
    update();
}

void CollageViewer::update() {
    if (!status_) return;
    std::wstring info;
    if (failed_) info = prefs_->label(L"无法读取这张图片", L"Couldn't load this image");
    else if (!pixels_) info = prefs_->label(L"正在读取原图…", L"Loading full-size image…");
    else {
        info = std::to_wstring(pixels_->width()) + L" × " + std::to_wstring(pixels_->height()) + L" px    ";
        const auto percent = std::lround(view_.scale() * 100);
        info += percent ? std::to_wstring(percent) + L"%" : L"<1%";
    }
    SetWindowTextW(status_, info.c_str());
    EnableWindow(GetDlgItem(window_, Fit), pixels_ != nullptr);
    EnableWindow(GetDlgItem(window_, Actual), pixels_ != nullptr);
    if (source_ && count_ > 1) {
        EnableWindow(GetDlgItem(window_, Previous), *source_ > 0);
        EnableWindow(GetDlgItem(window_, Next), *source_ + 1 < count_);
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void CollageViewer::paint() {
    PAINTSTRUCT paint{};
    BeginPaint(window_, &paint);
    struct End { HWND w; PAINTSTRUCT& p; ~End() { EndPaint(w, &p); } } end{window_, paint};
    static const Image empty;
    if (!surface_.open(*graphics_, window_, empty, false)) return;
    auto& target = *surface_.target.Get();
    const auto source = view_.visible_source();
    const auto destination = view_.screen_rect(source);
    if (pixels_ && !destination.empty()) {
        const int limit = static_cast<int>(target.GetMaximumBitmapSize());
        const Point size{std::min({source.width(), destination.width(), limit}),
                         std::min({source.height(), destination.height(), limit})};
        if (!surface_.bitmap || source != uploaded_ || size != uploaded_size_) {
            // Only upload the visible pixels. Even a narrow image taller than the device's texture limit can be inspected.
            if (size == Point{source.width(), source.height()}) surface_.bitmap = make_bitmap(target, *pixels_, source);
            else surface_.bitmap = make_bitmap(target, sample_collage_image(*pixels_, source, size));
            uploaded_ = source;
            uploaded_size_ = size;
        }
    }
    const auto theme = UiTheme::load(prefs_->appearance, prefs_->surface_style);
    const float scale = dpi_ / 96.0f;
    target.BeginDraw();
    target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target.Clear(theme.canvas_bg);
    Painter painter(target, *graphics_);
    const auto stage = view_.stage();
    if (!stage.empty() && !theme.contrast) {
        painter.fill(stage, theme.dark ? color(0xff0b0d11) : color(0xffe9edf4));
    }
    if (surface_.bitmap && !destination.empty()) {
        target.PushAxisAlignedClip(box(stage), D2D1_ANTIALIAS_MODE_ALIASED);
        target.DrawBitmap(surface_.bitmap.Get(), box(destination), 1.0f, view_.scale() >= 1
            ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        target.PopAxisAlignedClip();
        const auto percent = std::lround(view_.scale() * 100);
        if (percent > 0 && !stage.empty()) {
            const std::wstring hud = std::to_wstring(percent) + L"%";
            const int hud_w = dip(56, dpi_), hud_h = dip(26, dpi_), pad = dip(10, dpi_);
            const Rect pill{stage.right - pad - hud_w, stage.top + pad, stage.right - pad, stage.top + pad + hud_h};
            paint_porcelain_panel(painter, pill, hud_h * 0.5f, theme, scale, true);
            painter.centered(pill, hud, 12.0f * scale, theme.ink_primary, true);
        }
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void CollageViewer::turn(int direction) {
    if (!source_ || (direction < 0 ? *source_ == 0 : *source_ + 1 >= count_)) return;
    source_ = direction < 0 ? *source_ - 1 : *source_ + 1;
    SendMessageW(owner_, collage_view_requested, 0, 0);
}

void CollageViewer::zoom(double scale, Point anchor) {
    if (!pixels_) return;
    view_.zoom(scale, anchor);
    update();
}

void CollageViewer::command(unsigned id) {
    switch (id) {
    case Previous: turn(-1); break;
    case Next: turn(1); break;
    case Fit: view_.fit(); update(); break;
    case Actual: zoom(1, view_.center()); break;
    case Close: close(); break;
    }
}

bool CollageViewer::route(MSG& msg) {
    if (!window_ || (msg.hwnd != window_ && !IsChild(window_, msg.hwnd))) return false;
    if (msg.message == WM_KEYDOWN) {
        const auto key = msg.wParam;
        if (key == VK_ESCAPE) { close(); return true; }
        if (key == '0' || key == VK_NUMPAD0) { command(Fit); return true; }
        if (key == '1' || key == VK_NUMPAD1) { command(Actual); return true; }
        if (key == VK_ADD || key == VK_OEM_PLUS || key == VK_SUBTRACT || key == VK_OEM_MINUS) {
            zoom(view_.scale() * (key == VK_ADD || key == VK_OEM_PLUS ? 1.25 : 0.8), view_.center());
            return true;
        }
        if (key >= VK_LEFT && key <= VK_DOWN && (GetKeyState(VK_CONTROL) < 0 || !source_)) {
            const int n = dip(48, dpi_);
            view_.pan({key == VK_LEFT ? n : key == VK_RIGHT ? -n : 0, key == VK_UP ? n : key == VK_DOWN ? -n : 0});
            InvalidateRect(window_, nullptr, FALSE);
            return true;
        }
        if (key == VK_LEFT || key == VK_PRIOR) { turn(-1); return true; }
        if (key == VK_RIGHT || key == VK_NEXT) { turn(1); return true; }
        if (key == VK_RETURN && msg.hwnd != window_) { command(GetDlgCtrlID(msg.hwnd)); return true; }
    }
    return IsDialogMessageW(window_, &msg) != FALSE;
}

LRESULT CollageViewer::message(UINT msg, WPARAM wp, LPARAM lp) {
    const Point pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_CLOSE: close(); return 0;
    case WM_COMMAND:
        if (lp && HIWORD(wp) == BN_CLICKED) command(LOWORD(wp));
        return 0;
    case WM_PAINT: paint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lp);
        info.ptMinTrackSize = {dip(420, dpi_), dip(220, dpi_)};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto r = rect(*reinterpret_cast<const RECT*>(lp));
        SetWindowPos(window_, nullptr, r.left, r.top, r.width(), r.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        fonts(); layout(); return 0;
    }
    case WM_THEMECHANGED: case WM_SETTINGCHANGE: if (status_) { fonts(); update(); } return 0;
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, rgb(palette_.ink)); SetBkColor(dc, rgb(palette_.panel)); SetDCBrushColor(dc, rgb(palette_.panel));
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_MOUSEWHEEL: {
        POINT anchor{pt.x, pt.y}; ScreenToClient(window_, &anchor);
        if (view_.stage().contains(point(anchor))) zoom(view_.scale() * std::pow(1.25, GET_WHEEL_DELTA_WPARAM(wp) / 120.0), point(anchor));
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (pixels_ && view_.frame().contains(pt) && view_.stage().contains(pt)) { SetFocus(window_); drag_ = pt; SetCapture(window_); }
        return 0;
    case WM_MOUSEMOVE:
        if (drag_) { view_.pan({pt.x - drag_->x, pt.y - drag_->y}); drag_ = pt; InvalidateRect(window_, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP: if (GetCapture() == window_) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: drag_.reset(); return 0;
    }
    return DefWindowProcW(window_, msg, wp, lp);
}

LRESULT CALLBACK CollageViewer::dispatch(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<CollageViewer*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<CollageViewer*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        self->window_ = nullptr;
        self->status_ = nullptr;
        self->drag_.reset();
        self->pixels_.reset();
        self->surface_.reset();
        self->source_.reset();
        if (self->font_) { DeleteObject(self->font_); self->font_ = nullptr; }
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, msg, wp, lp);
    }
    try { return self->message(msg, wp, lp); }
    catch (...) { return 0; }
}

} // namespace wsnip::win
