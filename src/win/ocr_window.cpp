#include "win/ocr_window.hpp"
#include "core/collage.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Ocr";
constexpr UINT recognition_ready = WM_APP + 47;
constexpr UINT_PTR fade_timer = 1;
enum Button { Copy = 1, Review, Close };

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<BYTE>(value.r * 255), static_cast<BYTE>(value.g * 255), static_cast<BYTE>(value.b * 255));
}

void place(HWND window, Rect area) {
    SetWindowPos(window, nullptr, area.left, area.top, std::max(1, area.width()), std::max(1, area.height()), SWP_NOACTIVATE | SWP_NOZORDER);
}
} // namespace

OcrWindow::OcrWindow(HWND host, const Preferences& prefs) : host_(host), prefs_(prefs) {}

OcrWindow::~OcrWindow() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
}

bool OcrWindow::open(Image image, Point anchor, bool alternate) {
    if (image.empty() || !graphics_.open()) return false;
    source_size_ = {image.width(), image.height()};
    const auto monitor = monitor_bounds(anchor);
    const bool review = review_ocr(prefs_.ocr_presentation, source_size_, {monitor.width(), monitor.height()}, alternate);
    review_long_ = prefs_.ocr_presentation == OcrPresentation::Automatic && !alternate && !review;
    const auto fit = aspect_fit_rect({0, 0, 1440, 1080}, source_size_);
    proxy_ = fit.width() < image.width() || fit.height() < image.height()
        ? sample_collage_image(image, image.bounds(), {fit.width(), fit.height()}) : image;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.hInstance = instance;
    type.lpfnWndProc = dispatch;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = window_class;
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    dpi_ = monitor_dpi(anchor);
    const auto area = work_area(anchor);
    const int width = std::min(area.width(), dip(478, dpi_));
    const int height = std::min(area.height(), dip(123, dpi_));
    const int edge = dip(18, dpi_);
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, prefs_.label(L"WSnip 离线识字", L"WSnip Offline OCR"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        std::max(area.left, area.right - width - edge), std::max(area.top, area.bottom - height - edge), width, height,
        host_, nullptr, instance, this);
    if (!window_) return false;
    const auto child = [&](const wchar_t* kind, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0) {
        return CreateWindowExW(extended, kind, label, WS_CHILD | style, 0, 0, 1, 1, window_,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    source_label_ = child(L"STATIC", prefs_.label(L"原图", L"Source image"), SS_CENTERIMAGE);
    preview_ = child(L"STATIC", prefs_.label(L"原图预览", L"Source preview"), SS_NOTIFY);
    text_label_ = child(L"STATIC", prefs_.label(L"识字结果", L"Recognized text"), SS_CENTERIMAGE);
    text_ = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, WS_EX_CLIENTEDGE);
    status_ = child(L"STATIC", L"", WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    copy_ = child(L"BUTTON", prefs_.label(L"复制全文", L"Copy all"), WS_TABSTOP, Button::Copy);
    review_ = child(L"BUTTON", prefs_.label(L"改看双栏", L"Open review"), WS_VISIBLE | WS_TABSTOP, Button::Review);
    close_ = child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_VISIBLE | WS_TABSTOP, Button::Close);
    if (!source_label_ || !preview_ || !text_label_ || !text_ || !status_ || !copy_ || !review_ || !close_ ||
        !SetWindowSubclass(preview_, preview_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    EnableWindow(copy_, FALSE);
    appearance();
    layout();
    status(L"正在离线识字…", L"Recognizing text offline…");
    if (review) show_review();
    else ShowWindow(window_, SW_SHOWNOACTIVATE);
    const auto language = prefs_.ocr_language;
    worker_ = std::jthread([this, hwnd = window_, pixels = std::move(image), language](std::stop_token stop) {
        const std::wstring_view tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
        try { result_ = recognize_text(pixels, stop, tag); } catch (...) { result_ = {}; }
        PostMessageW(hwnd, recognition_ready, 0, 0);
    });
    return true;
}

void OcrWindow::focus() {
    if (closing_) return;
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
}

void OcrWindow::appearance() {
    palette_ = Palette::load(prefs_.appearance);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
    background_ = CreateSolidBrush(rgb(palette_.panel));
    const BOOL dark = !high_contrast() && (prefs_.appearance == Appearance::Dark ||
        (prefs_.appearance == Appearance::System && system_dark()));
    field_ = CreateSolidBrush(high_contrast() ? GetSysColor(COLOR_WINDOW) : dark ? RGB(27, 32, 42) : RGB(255, 255, 255));
    DwmSetWindowAttribute(window_, 20, &dark, sizeof(dark));
    const auto font = CreateFontW(-dip(14, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    for (auto control : {source_label_, preview_, text_label_, text_, status_, copy_, review_, close_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (font_) DeleteObject(font_);
    font_ = font;
    InvalidateRect(window_, nullptr, TRUE);
    InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::layout() {
    if (!status_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int edge = dip(12, dpi_), gap = dip(8, dpi_), button = dip(104, dpi_), height = dip(28, dpi_);
    const int footer = area.bottom - edge - height;
    const int right = area.right - edge;
    place(close_, {right - button, footer, right, footer + height});
    const int action = right - 2 * button - gap;
    place(copy_, {action, footer, action + button, footer + height});
    place(review_, {action, footer, action + button, footer + height});
    place(status_, {edge, reviewing_ ? footer : edge, reviewing_ ? action - gap : right, reviewing_ ? footer + height : edge + height});
    if (!reviewing_) return;
    const int middle = area.right / 2;
    const int top = edge + dip(24, dpi_);
    place(source_label_, {edge, edge, middle - gap, top});
    place(text_label_, {middle + gap, edge, right, top});
    place(preview_, {edge, top, middle - gap, footer - gap});
    place(text_, {middle + gap, top, right, footer - gap});
}

void OcrWindow::show_review() {
    if (reviewing_) return;
    reviewing_ = true;
    KillTimer(window_, fade_timer);
    RECT current{};
    GetWindowRect(window_, &current);
    const auto rect_ = work_area(handle_point(rect(current), Handle::None));
    const int width = std::min(rect_.width(), dip(920, dpi_));
    const int height = std::min(rect_.height(), dip(565, dpi_));
    SetWindowLongPtrW(window_, GWL_STYLE, GetWindowLongPtrW(window_, GWL_STYLE) | WS_THICKFRAME | WS_MAXIMIZEBOX);
    SetWindowPos(window_, nullptr, rect_.left + (rect_.width() - width) / 2, rect_.top + (rect_.height() - height) / 2,
                 width, height, SWP_NOZORDER | SWP_FRAMECHANGED);
    ShowWindow(review_, SW_HIDE);
    for (auto control : {source_label_, preview_, text_label_, text_, copy_}) ShowWindow(control, SW_SHOWNA);
    layout();
    focus();
    SetFocus(text_);
}

void OcrWindow::paint_preview() {
    if (proxy_.empty() || !surface_.open(graphics_, preview_, proxy_)) return;
    RECT client{};
    GetClientRect(preview_, &client);
    drawn_ = aspect_fit_rect(rect(client).inflated(-dip(5, dpi_)), source_size_);
    auto& target = *surface_.target.Get();
    Painter pen(target, graphics_);
    target.BeginDraw();
    target.Clear(palette_.panel);
    target.DrawBitmap(surface_.bitmap.Get(), box(drawn_));
    if (active_line_ && *active_line_ < result_.lines.size()) {
        const auto line = result_.lines[*active_line_].bounds;
        const auto x = [&](int p) { return drawn_.left + MulDiv(p, drawn_.width(), source_size_.x); };
        const auto y = [&](int p) { return drawn_.top + MulDiv(p, drawn_.height(), source_size_.y); };
        pen.border({x(line.left), y(line.top), x(line.right), y(line.bottom)}, palette_.blue, 2);
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void OcrWindow::select_line(Point cursor) {
    if (worker_.joinable() || !drawn_.contains(cursor)) return;
    const Point source{MulDiv(cursor.x - drawn_.left, source_size_.x, drawn_.width()),
                       MulDiv(cursor.y - drawn_.top, source_size_.y, drawn_.height())};
    size_t start = 0;
    for (size_t index = 0; index < result_.lines.size(); ++index) {
        const auto& line = result_.lines[index];
        const auto end = start + line.text.size();
        if (line.bounds.contains(source)) {
            active_line_ = index;
            SendMessageW(text_, EM_SETSEL, start, end);
            SendMessageW(text_, EM_SCROLLCARET, 0, 0);
            SetFocus(text_);
            InvalidateRect(preview_, nullptr, FALSE);
            return;
        }
        start = end + 2;
    }
}

void OcrWindow::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
}

void OcrWindow::ready() {
    if (worker_.joinable()) worker_.join();
    if (closing_) { PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    if (result_.status == OcrStatus::Unavailable) {
        status(L"识字语言不可用。请在 Windows 安装对应的 OCR 语言包。",
               L"OCR language unavailable. Install its Windows OCR language pack.");
        return;
    }
    if (result_.status == OcrStatus::InputTooLarge) {
        status(L"图片太长，请分段框选后再试。", L"Image is too long. Select a smaller region and try again.");
        return;
    }
    if (result_.status != OcrStatus::Complete) {
        status(L"识字未完成，请重试。", L"Couldn't finish recognition. Try again.");
        return;
    }
    recognized_ = join_ocr_lines(result_.lines);
    if (recognized_.empty()) { status(L"没有识别到文字。", L"No text found."); return; }
    SetWindowTextW(text_, recognized_.c_str());
    EnableWindow(copy_, TRUE);
    if (reviewing_) status(L"识字已完成", L"Recognition complete");
    else {
        copy_result(false);
        if (review_long_ && result_.lines.size() > 15) show_review();
    }
}

void OcrWindow::copy_result(bool selection) {
    if (recognized_.empty()) return;
    DWORD start{}, end{};
    if (selection) SendMessageW(text_, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto value = std::wstring_view(recognized_);
    const bool copied = copy_text(window_, start < end && end <= value.size() ? value.substr(start, end - start) : value);
    if (copied) {
        status(L"文字已复制", L"Text copied");
        if (!reviewing_) SetTimer(window_, fade_timer, 2200, nullptr);
    } else {
        show_review();
        status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    }
}

void OcrWindow::close() {
    if (closing_) return;
    closing_ = true;
    KillTimer(window_, fade_timer);
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool OcrWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) { close(); return true; }
    if (message.message == WM_KEYDOWN && message.wParam == 'C' && GetKeyState(VK_CONTROL) < 0) {
        copy_result(message.hwnd == text_);
        return true;
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT OcrWindow::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case recognition_ready: ready(); return 0;
    case WM_CLOSE: close(); return 0;
    case WM_TIMER: if (wp == fade_timer) close(); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {dip(455, dpi_), dip(123, dpi_)};
        return 0;
    case WM_DPICHANGED:
        dpi_ = HIWORD(wp);
        place(window_, rect(*reinterpret_cast<const RECT*>(lp)));
        appearance();
        layout();
        return 0;
    case WM_THEMECHANGED: case WM_SETTINGCHANGE: if (status_) appearance(); break;
    case WM_ERASEBKGND: {
        RECT area{};
        GetClientRect(window_, &area);
        FillRect(reinterpret_cast<HDC>(wp), &area, background_ ? background_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        auto dc = reinterpret_cast<HDC>(wp);
        auto brush = reinterpret_cast<HWND>(lp) == text_ ? field_ : background_;
        if (!brush) break;
        LOGBRUSH details{};
        GetObjectW(brush, sizeof(details), &details);
        SetTextColor(dc, rgb(palette_.ink));
        SetBkColor(dc, details.lbColor);
        return reinterpret_cast<LRESULT>(brush);
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp)) {
            case Button::Copy: copy_result(false); return 0;
            case Button::Review: show_review(); return 0;
            case Button::Close: close(); return 0;
            }
        }
        break;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

LRESULT CALLBACK OcrWindow::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<OcrWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<OcrWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_NCDESTROY) {
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) { self->close(); return 0; }
}

LRESULT CALLBACK OcrWindow::preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<OcrWindow*>(custom);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        if (BeginPaint(window, &paint)) {
            try { self.paint_preview(); } catch (...) { self.surface_.reset(); }
            EndPaint(window, &paint);
        }
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_LBUTTONUP) { self.select_line({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}); return 0; }
    if (message == WM_SIZE) InvalidateRect(window, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, preview_proc, id);
    return DefSubclassProc(window, message, wp, lp);
}

} // namespace wsnip::win
