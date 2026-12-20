#include "win/history_preview.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <utility>
#include <windowsx.h>

namespace wsnip::win {
namespace {
constexpr auto preview_class = L"WSnip.HistoryPreview";
constexpr UINT preview_ready = WM_APP + 45;
constexpr UINT text_ready = WM_APP + 1;
constexpr int button_base = 740;
constexpr Point preview_limit{1920, 1440};
} // namespace

HistoryPreview::HistoryPreview(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
                               Recognize recognize)
    : host_(host), history_(history), clipboard_(clipboard), prefs_(prefs), recognize_(std::move(recognize)) {}

HistoryPreview::~HistoryPreview() {
    clear_text();
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
}

bool HistoryPreview::present(std::vector<CaptureEntry> entries, size_t index) {
    if (closing_ || index >= entries.size()) return false;
    if (!window_) {
        if (!graphics_.open()) return false;
        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = dispatch;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = preview_class;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        const auto launch = screen_cursor();
        dpi_ = monitor_dpi(launch);
        const auto desktop = work_area(launch);
        const int width = std::min(dip(780, dpi_), desktop.width());
        const int height = std::min(dip(560, dpi_), desktop.height());
        const auto center = handle_point(desktop, Handle::None);
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_CONTROLPARENT, preview_class, L"WSnip",
            (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX) | WS_CLIPCHILDREN,
            center.x - width / 2, center.y - height / 2, width, height, host_, nullptr, cls.hInstance, this);
        if (!window_) return false;
        status_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX,
            0, 0, 0, 0, window_, nullptr, cls.hInstance, nullptr);
        const std::array labels{prefs_.label(L"上一张", L"Previous"), prefs_.label(L"下一张", L"Next"),
            prefs_.label(L"复制原图", L"Copy image"), prefs_.label(L"识字", L"OCR"), prefs_.label(L"关闭", L"Close")};
        for (int i = 0; i < Count; ++i) {
            buttons_[i] = CreateWindowExW(0, L"BUTTON", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_base + i)), cls.hInstance, nullptr);
            if (!buttons_[i]) return false;
        }
        if (!status_) return false;
        fonts();
        apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
        layout();
        set_excluded_from_capture(window_);
    }
    entries_ = std::move(entries);
    select(index);
    ShowWindow(window_, SW_SHOWNORMAL);
    SetForegroundWindow(window_);
    SetFocus(window_);
    return true;
}

void HistoryPreview::fonts() {
    const auto font = CreateFontW(-dip(13, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!font) return;
    for (const auto button : buttons_) SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(status_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (font_) DeleteObject(font_);
    font_ = font;
}

void HistoryPreview::layout() {
    if (!status_) return;
    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right, height = client.bottom;
    const int edge = dip(12, dpi_), gap = dip(6, dpi_), h = dip(28, dpi_);
    const int footer = std::max(0, height - edge - h);
    const int button = std::max(0, std::min(dip(92, dpi_), (width - 2 * edge - (Count - 1) * gap) / Count));
    viewport_ = {edge, edge, width - edge, footer - dip(28, dpi_)};
    for (int i = 0; i < Count; ++i) {
        const int x = i < Copy ? edge + i * (button + gap) : width - edge - (Count - i) * button - (Close - i) * gap;
        MoveWindow(buttons_[i], x, footer, button, h, TRUE);
    }
    MoveWindow(status_, edge, footer - dip(24, dpi_), std::max(0, width - 2 * edge), dip(20, dpi_), TRUE);
    InvalidateRect(window_, nullptr, FALSE);
}

void HistoryPreview::paint() {
    PAINTSTRUCT painting{};
    BeginPaint(window_, &painting);
    struct End { HWND window; PAINTSTRUCT& paint; ~End() { EndPaint(window, &paint); } } end{window_, painting};
    if (!surface_.open(graphics_, window_, {}, false)) return;
    if (!surface_.bitmap && preview_) surface_.bitmap = make_bitmap(*surface_.target.Get(), *preview_);
    auto* target = surface_.target.Get();
    target->BeginDraw();
    const auto palette = Palette::load(prefs_.appearance);
    target->Clear(palette.panel);
    if (surface_.bitmap && !viewport_.empty()) {
        const auto image_area = placement();
        Painter painter(*target, graphics_);
        painter.fill(image_area.inflated(1), palette.edge);
        target->DrawBitmap(surface_.bitmap.Get(), box(image_area), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        paint_image_text(painter, text_, {preview_->width(), preview_->height()}, image_area);
    }
    if (FAILED(target->EndDraw())) surface_.reset();
}

void HistoryPreview::select(size_t index) {
    index_ = index;
    clear_text();
    preview_.reset();
    surface_.bitmap.Reset();
    const auto size = entries_[index_].size;
    const auto title = std::wstring(prefs_.label(L"最近截图", L"Recent captures")) + L"  ·  " + std::to_wstring(index_ + 1) + L" / " +
        std::to_wstring(entries_.size()) + L"  ·  " + std::to_wstring(size.x) + L" × " + std::to_wstring(size.y);
    SetWindowTextW(window_, title.c_str());
    request(Job::Preview);
}

void HistoryPreview::step(int direction) {
    const auto count = static_cast<int>(entries_.size());
    if (count > 1) select(static_cast<size_t>((static_cast<int>(index_) + direction + count) % count));
}

void HistoryPreview::request(Job job) {
    if (closing_ || (job != Job::Preview && (!preview_ || running_ == job))) return;
    if (job == Job::Ocr) ocr_alternate_ = GetKeyState(VK_MENU) < 0;
    ++request_id_;
    pending_ = job;
    status_message_ = job == Job::Copy ? prefs_.label(L"正在复制原图…", L"Copying original…")
                                       : prefs_.label(L"正在读取截图…", L"Loading capture…");
    if (worker_.joinable()) worker_.request_stop();
    else start_pending();
    update();
}

void HistoryPreview::start_pending() {
    if (closing_ || pending_ == Job::Idle) return;
    running_ = std::exchange(pending_, Job::Idle);
    running_id_ = request_id_;
    try {
        worker_ = std::jthread([this, window = window_, entry = entries_[index_], job = running_](std::stop_token stop) {
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(com)) {
                try {
                    if (!stop.stop_requested()) {
                        auto image = history_.snapshot(entry, job == Job::Preview ? preview_limit : Point{});
                        if (!stop.stop_requested()) decoded_ = std::move(image);
                    }
                } catch (...) {}
                CoUninitialize();
            }
            PostMessageW(window, preview_ready, 0, 0);
        });
    } catch (...) {
        running_ = Job::Idle;
        status_message_ = prefs_.label(L"无法读取截图。", L"Couldn't load the capture.");
    }
}

void HistoryPreview::settle() {
    if (!worker_.joinable()) return;
    worker_.join();
    const auto job = std::exchange(running_, Job::Idle);
    auto image = std::exchange(decoded_, {});
    if (closing_) {
        PostMessageW(host_, history_preview_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (running_id_ == request_id_) {
        if (!image) status_message_ = prefs_.label(L"无法读取截图。", L"Couldn't load the capture.");
        else if (job == Job::Copy) status_message_ = clipboard_.copy(host_, std::move(image))
            ? prefs_.label(L"已复制原图", L"Original image copied")
            : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
        else if (job == Job::Ocr) {
            RECT bounds{};
            GetWindowRect(window_, &bounds);
            if (recognize_ && recognize_(std::move(image), handle_point(rect(bounds), Handle::None), ocr_alternate_)) {
                close();
                return;
            }
            status_message_ = prefs_.label(L"无法打开识字窗口。", L"Couldn't open the OCR window.");
        } else {
            preview_ = std::move(image);
            status_message_ = L"";
            start_text_scan(false);
        }
    }
    start_pending();
    update();
}

void HistoryPreview::update() {
    SetWindowTextW(status_, status_message_ ? status_message_ : L"");
    EnableWindow(buttons_[Previous], entries_.size() > 1);
    EnableWindow(buttons_[Next], entries_.size() > 1);
    EnableWindow(buttons_[Copy], preview_ && running_ != Job::Copy);
    EnableWindow(buttons_[Ocr], preview_ && running_ != Job::Ocr && static_cast<bool>(recognize_));
    InvalidateRect(window_, nullptr, FALSE);
}

void HistoryPreview::close() {
    if (closing_) return;
    closing_ = true;
    ShowWindow(window_, SW_HIDE);
    clear_text();
    preview_.reset();
    surface_.reset();
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, history_preview_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool HistoryPreview::route(MSG& message) {
    if (closing_ || !window_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if ((message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN) && message.wParam == 'T') {
        request(Job::Ocr);
        return true;
    }
    if (message.message == WM_KEYDOWN) {
        const bool control = GetKeyState(VK_CONTROL) < 0;
        switch (message.wParam) {
        case VK_ESCAPE:
            if (text_.clear()) text_changed(true);
            else close();
            return true;
        case VK_SPACE: if (message.hwnd == window_) { close(); return true; } break;
        case VK_LEFT: case VK_RIGHT: {
            const bool shift = GetKeyState(VK_SHIFT) < 0;
            if (const auto caret = text_.caret(); caret && (shift || control)) {
                const auto next = message.wParam == VK_LEFT ? *caret - (*caret > 0) : std::min(*caret + 1, text_.size() - 1);
                if (shift) text_.extend(next);
                else text_.select(next, next);
                text_changed(true);
            } else step(message.wParam == VK_LEFT ? -1 : 1);
            return true;
        }
        case 'A': if (control && preview_) { start_text_scan(true); return true; } break;
        case 'C':
            if (control) {
                const auto selected = text_.text();
                if (selected.empty()) request(Job::Copy);
                else {
                    status_message_ = copy_text(window_, selected) ? prefs_.label(L"已复制所选文字", L"Selected text copied")
                        : prefs_.label(L"无法写入剪贴板。", L"Couldn't write to the clipboard.");
                    update();
                }
                return true;
            }
            break;
        }
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

Rect HistoryPreview::placement() const {
    if (!preview_) return {};
    return aspect_fit_rect(viewport_, {preview_->width(), preview_->height()});
}

std::optional<size_t> HistoryPreview::text_hit(Point point, bool nearest) const {
    if (!preview_ || !text_.size() || text_language_ != prefs_.ocr_language) return {};
    const auto area = placement();
    if (area.empty() || (!nearest && !area.contains(point))) return {};
    return text_.hit(image_text_pixel(point, area, {preview_->width(), preview_->height()}), nearest);
}

void HistoryPreview::start_text_scan(bool select_all) {
    if (!preview_) return;
    if (text_language_ != prefs_.ocr_language) {
        clear_text();
        text_changed(false);
    }
    text_language_ = prefs_.ocr_language;
    if (select_all && text_.size()) {
        focus_text();
        text_.select(0, text_.size() - 1);
        text_changed(true);
        return;
    }
    if (!text_scan_ && (select_all || !text_attempted_))
        text_scan_ = ImageTextScan::start(window_, text_ready, preview_, text_language_);
    if (select_all && text_scan_) {
        focus_text();
        text_select_all_ = true;
        status_message_ = prefs_.label(L"正在离线识字…", L"Recognizing text offline…");
        update();
    }
}

void HistoryPreview::finish_text_scan(WPARAM ticket) {
    if (!text_scan_ || !text_scan_->take(ticket, text_)) return;
    text_scan_.reset();
    text_attempted_ = true;
    if (std::exchange(text_select_all_, false)) {
        if (text_.size()) {
            status_message_ = L"";
            text_.select(0, text_.size() - 1);
            text_changed(true);
        } else status_message_ = prefs_.label(L"未找到可选择的文字。", L"No selectable text found.");
        update();
    }
    const auto pointer = screen_cursor();
    if (WindowFromPoint({pointer.x, pointer.y}) == window_)
        SendMessageW(window_, WM_SETCURSOR, reinterpret_cast<WPARAM>(window_), HTCLIENT);
}

void HistoryPreview::clear_text() {
    if (text_scan_) text_scan_->cancel();
    text_scan_.reset();
    text_ = {};
    text_attempted_ = text_select_all_ = text_dragging_ = false;
    if (window_ && GetCapture() == window_) ReleaseCapture();
    text_accessibility_.clear(window_);
}

void HistoryPreview::focus_text() {
    text_accessibility_.attach(window_, prefs_.label(L"截图预览文字", L"Text in capture preview"),
        prefs_.label(L"Ctrl+A 全选，Ctrl 加左右方向键选词。Shift 加左右方向键扩选，Ctrl+C 复制。",
                     L"Ctrl+A selects all. Ctrl with Left or Right selects a word. Shift with Left or Right extends selection. Ctrl+C copies text."));
    if (GetForegroundWindow() == window_) SetFocus(window_);
}

void HistoryPreview::text_changed(bool announce) {
    const auto region = native(viewport_);
    InvalidateRect(window_, &region, FALSE);
    if (announce) text_accessibility_.announce(window_, text_.text());
}

LRESULT CALLBACK HistoryPreview::dispatch(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<HistoryPreview*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<HistoryPreview*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    if (message == WM_NCDESTROY) {
        self->clear_text();
        self->window_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) { self->close(); return message == WM_NCCREATE ? FALSE : 0; }
}

LRESULT HistoryPreview::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_SETCURSOR:
        if (reinterpret_cast<HWND>(wp) == window_ && LOWORD(lp) == HTCLIENT &&
            (text_dragging_ || text_hit(client_cursor(window_)))) {
            SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        if (const auto word = text_hit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
            if ((wp & MK_SHIFT) && text_.caret()) text_.extend(*word);
            else text_.select(*word, *word);
            focus_text();
            text_dragging_ = true;
            SetCapture(window_);
            text_changed(true);
        } else if (text_.clear()) text_changed(true);
        return 0;
    case WM_MOUSEMOVE: {
        const Point pointer{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (text_dragging_) {
            if (const auto word = text_hit(pointer, true); word && text_.extend(*word)) text_changed(false);
        } else if (placement().contains(pointer)) start_text_scan(false);
        return 0;
    }
    case WM_LBUTTONUP:
        if (text_dragging_) {
            if (const auto word = text_hit({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true)) text_.extend(*word);
            text_dragging_ = false;
            if (GetCapture() == window_) ReleaseCapture();
            text_changed(true);
        }
        return 0;
    case WM_CAPTURECHANGED: case WM_CANCELMODE: text_dragging_ = false; return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto area = rect(*reinterpret_cast<const RECT*>(lp));
        SetWindowPos(window_, nullptr, area.left, area.top, area.width(), area.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        if (status_) { fonts(); layout(); }
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lp);
        const auto area = work_area(screen_cursor());
        limits.ptMinTrackSize = {std::min(dip(370, dpi_), area.width()), std::min(dip(240, dpi_), area.height())};
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto palette = Palette::load(prefs_.appearance);
        const auto rgb = [](D2D1_COLOR_F c) { return RGB(255 * c.r, 255 * c.g, 255 * c.b); };
        SetBkColor(dc, rgb(palette.panel));
        SetTextColor(dc, rgb(palette.ink));
        SetDCBrushColor(dc, rgb(palette.panel));
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp) - button_base) {
            case Previous: step(-1); break;
            case Next: step(1); break;
            case Copy: request(Job::Copy); break;
            case Ocr: request(Job::Ocr); break;
            case Close: close(); break;
            }
        }
        return 0;
    case WM_CLOSE: close(); return 0;
    case preview_ready: settle(); return 0;
    case text_ready: finish_text_scan(wp); return 0;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

} // namespace wsnip::win
