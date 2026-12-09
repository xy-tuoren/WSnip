#include "win/ocr_window.hpp"
#include "win/barcode_actions.hpp"
#include "core/collage.hpp"
#include "core/formula.hpp"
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
constexpr UINT_PTR progress_timer = 2;
enum Button { Copy = 1, Review, Close, CopyTable, Codes, FormulaFormat };

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<BYTE>(value.r * 255), static_cast<BYTE>(value.g * 255), static_cast<BYTE>(value.b * 255));
}

void place(HWND window, Rect area) {
    SetWindowPos(window, nullptr, area.left, area.top, std::max(1, area.width()), std::max(1, area.height()), SWP_NOACTIVATE | SWP_NOZORDER);
}
} // namespace

OcrWindow::OcrWindow(HWND host, const Preferences& prefs, OcrMode mode) : host_(host), prefs_(prefs), mode_(mode) {}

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
    const Point size{image.width(), image.height()};
    panoramic_ = size.y >= 3LL * size.x || size.x >= 3LL * size.y;
    const auto monitor = monitor_bounds(anchor);
    const bool formula = mode_ == OcrMode::Formula;
    const bool review = formula || review_ocr(prefs_.ocr_presentation, size, {monitor.width(), monitor.height()}, alternate);
    review_long_ = prefs_.ocr_presentation == OcrPresentation::Automatic && !alternate && !review;
    source_ = std::move(image);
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
    const auto title = formula ? prefs_.label(L"WSnip 公式识别", L"WSnip Formula Recognition")
                               : prefs_.label(L"WSnip 离线识字", L"WSnip Offline OCR");
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, title,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        std::max(area.left, area.right - width - edge), std::max(area.top, area.bottom - height - edge), width, height,
        host_, nullptr, instance, this);
    if (!window_) return false;
    set_excluded_from_capture(window_);
    const auto child = [&](const wchar_t* kind, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0) {
        return CreateWindowExW(extended, kind, label, WS_CHILD | style, 0, 0, 1, 1, window_,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    const auto source_label = panoramic_ ? prefs_.label(L"原图 · 滚轮或方向键查看", L"Source image · scroll or use arrows")
                                         : prefs_.label(L"原图", L"Source image");
    source_label_ = child(L"STATIC", source_label, SS_CENTERIMAGE | SS_ENDELLIPSIS);
    preview_ = child(L"STATIC", prefs_.label(L"原图预览", L"Source preview"), SS_NOTIFY | (panoramic_ ? WS_TABSTOP : 0));
    if (formula) {
        formula_label_ = child(L"STATIC", prefs_.label(L"公式预览", L"Formula preview"), SS_CENTERIMAGE);
        formula_preview_ = child(L"STATIC", prefs_.label(L"公式预览 · 方向键滚动", L"Formula preview · arrow keys scroll"),
            SS_NOTIFY | WS_TABSTOP | WS_HSCROLL | WS_VSCROLL, 0, WS_EX_CLIENTEDGE);
    }
    text_label_ = child(L"STATIC", formula ? prefs_.label(L"LaTeX 源码", L"LaTeX source")
                                         : prefs_.label(L"识字结果", L"Recognized text"), SS_CENTERIMAGE);
    text_ = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, WS_EX_CLIENTEDGE);
    if (formula) {
        SendMessageW(text_, EM_SETLIMITTEXT, formula_character_limit, 0);
        formula_format_label_ = child(L"STATIC", prefs_.label(L"复制格式", L"Copy format"), SS_CENTERIMAGE);
        formula_format_ = child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS,
            Button::FormulaFormat);
        const wchar_t* formats[] = { prefs_.label(L"纯 LaTeX", L"Raw LaTeX"), prefs_.label(L"$ 行内 $", L"$ Inline $"),
            prefs_.label(L"$$ 行间 $$", L"$$ Display $$"), prefs_.label(L"\\[ 块级 \\]", L"\\[ Display \\]") };
        for (const auto format : formats) SendMessageW(formula_format_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(format));
        SendMessageW(formula_format_, CB_SETCURSEL, 0, 0);
    }
    status_ = child(L"STATIC", L"", WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS);
    copy_ = child(L"BUTTON", formula ? prefs_.label(L"复制 LaTeX", L"Copy LaTeX")
                                    : prefs_.label(L"复制全文", L"Copy all"), WS_TABSTOP, Button::Copy);
    copy_table_ = child(L"BUTTON", prefs_.label(L"复制表格", L"Copy table"), WS_TABSTOP, Button::CopyTable);
    codes_button_ = child(L"BUTTON", prefs_.label(L"码结果…", L"Codes…"), WS_TABSTOP, Button::Codes);
    review_ = child(L"BUTTON", prefs_.label(L"改看双栏", L"Open review"), WS_VISIBLE | WS_TABSTOP, Button::Review);
    close_ = child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_VISIBLE | WS_TABSTOP, Button::Close);
    if (!source_label_ || !preview_ || !text_label_ || !text_ || !status_ || !copy_ || !copy_table_ || !codes_button_ || !review_ || !close_ ||
        (formula && (!formula_label_ || !formula_format_label_ || !formula_format_ || !math_.attach(formula_preview_, graphics_))) ||
        !SetWindowSubclass(preview_, preview_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(text_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    EnableWindow(copy_, FALSE);
    appearance();
    layout();
    if (formula) status(L"正在离线识别公式…", L"Recognizing formula offline…");
    else status(L"正在离线识字…", L"Recognizing text offline…");
    if (review) show_review();
    else SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    const auto language = prefs_.ocr_language;
    started_ = GetTickCount64();
    SetTimer(window_, progress_timer, 1000, nullptr);
    worker_ = std::jthread([this, hwnd = window_, language, formula](std::stop_token stop) {
        const std::wstring_view tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
        try { result_ = formula ? recognize_formula(source_, stop, tag) : recognize_text(source_, stop, tag); }
        catch (...) { result_ = {}; }
        if (!formula && !stop.stop_requested()) {
            try { codes_ = read_barcodes(source_, source_.bounds(), stop); } catch (...) { codes_.clear(); }
        }
        PostMessageW(hwnd, recognition_ready, 0, 0);
    });
    return true;
}

void OcrWindow::appearance() {
    palette_ = Palette::load(prefs_.appearance);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
    background_ = CreateSolidBrush(rgb(palette_.panel));
    const BOOL dark = !high_contrast() && (prefs_.appearance == Appearance::Dark ||
        (prefs_.appearance == Appearance::System && system_dark()));
    const auto field = high_contrast() ? GetSysColor(COLOR_WINDOW) : dark ? RGB(27, 32, 42) : RGB(255, 255, 255);
    field_ = CreateSolidBrush(field);
    DwmSetWindowAttribute(window_, 20, &dark, sizeof(dark));
    const auto font = CreateFontW(-dip(14, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    for (auto control : {source_label_, preview_, text_label_, text_, status_, copy_, copy_table_, codes_button_, review_, close_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (mode_ == OcrMode::Formula) {
        for (auto control : {formula_label_, formula_format_label_, formula_format_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        math_.appearance(palette_, D2D1::ColorF(GetRValue(field) / 255.0f, GetGValue(field) / 255.0f,
            GetBValue(field) / 255.0f), dpi_);
    }
    if (font_) DeleteObject(font_);
    font_ = font;
    InvalidateRect(window_, nullptr, TRUE);
    InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::layout() {
    if (!status_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int edge = dip(12, dpi_), gap = dip(8, dpi_), height = dip(28, dpi_);
    const int controls = 2 + (reviewing_ && table_ready_ ? 1 : 0) + (codes_ready_ ? 1 : 0);
    const int right = area.right - edge;
    const int button = std::clamp((right - edge - gap * (controls - 1)) / controls, 1, dip(104, dpi_));
    const int footer = area.bottom - edge - height;
    int next_right = right;
    const auto action = [&](HWND control) {
        place(control, {next_right - button, footer, next_right, footer + height});
        next_right -= button + gap;
    };
    action(close_);
    action(reviewing_ ? copy_ : review_);
    if (reviewing_ && table_ready_) action(copy_table_);
    if (codes_ready_) action(codes_button_);
    const bool formula = mode_ == OcrMode::Formula;
    const bool footer_row = reviewing_ && !formula && next_right - edge >= dip(165, dpi_);
    const int status_top = footer_row ? footer : reviewing_ ? footer - gap - height : edge;
    place(status_, {edge, status_top, footer_row ? next_right : right, status_top + height});
    if (!reviewing_) return;
    const int middle = area.right / 2;
    const int top = edge + dip(24, dpi_);
    const int bottom = (footer_row ? footer : status_top) - gap;
    place(source_label_, {edge, edge, middle - gap, top});
    place(preview_, {edge, top, middle - gap, bottom});
    int code_top = edge;
    if (formula) {
        const int preview_bottom = top + std::max(dip(35, dpi_), (bottom - top) * 2 / 5);
        const int format_left = edge + dip(90, dpi_);
        place(formula_format_label_, {edge, footer, format_left - gap, footer + height});
        place(formula_format_, {format_left, footer, std::max(format_left + 1, std::min(next_right, format_left + dip(132, dpi_))),
                                footer + dip(145, dpi_)});
        place(formula_label_, {middle + gap, edge, right, top});
        place(formula_preview_, {middle + gap, top, right, preview_bottom});
        code_top = preview_bottom + gap;
    }
    place(text_label_, {middle + gap, code_top, right, code_top + dip(24, dpi_)});
    place(text_, {middle + gap, code_top + dip(24, dpi_), right, bottom});
    layout_preview();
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
                 width, height, SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    ShowWindow(review_, SW_HIDE);
    for (auto control : {source_label_, preview_, text_label_, text_, copy_}) ShowWindow(control, SW_SHOWNA);
    if (mode_ == OcrMode::Formula) {
        for (auto control : {formula_label_, formula_preview_, formula_format_label_, formula_format_}) ShowWindow(control, SW_SHOWNA);
    }
    if (table_ready_) {
        ShowWindow(copy_table_, SW_SHOWNA);
        status(L"已识别表格 · 按住 Alt 复制 TSV", L"Table recognized · hold Alt to copy TSV");
    }
    layout();
    SetForegroundWindow(window_);
    SetFocus(text_);
}

void OcrWindow::layout_preview() {
    RECT client{};
    GetClientRect(preview_, &client);
    const auto viewport = rect(client).inflated(-dip(5, dpi_));
    preview_region_ = ocr_preview_region({source_.width(), source_.height()}, {viewport.width(), viewport.height()}, preview_center_);
    drawn_ = aspect_fit_rect(viewport, {preview_region_.width(), preview_region_.height()});
    InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::paint_preview() {
    if (drawn_.empty() || !surface_.open(graphics_, preview_, proxy_, false)) return;
    const auto crop = preview_region_;
    const auto fit = aspect_fit_rect({0, 0, std::min({1440, drawn_.width(), crop.width()}),
                                            std::min({1080, drawn_.height(), crop.height()})}, {crop.width(), crop.height()});
    if (crop != proxy_region_ || proxy_.width() != fit.width() || proxy_.height() != fit.height()) {
        proxy_ = sample_collage_image(source_, crop, {fit.width(), fit.height()});
        proxy_region_ = crop;
        surface_.bitmap.Reset();
    }
    auto& target = *surface_.target.Get();
    if (!surface_.bitmap && !proxy_.empty()) surface_.bitmap = make_bitmap(target, proxy_);
    Painter pen(target, graphics_);
    target.BeginDraw();
    target.Clear(palette_.panel);
    if (surface_.bitmap) target.DrawBitmap(surface_.bitmap.Get(), box(drawn_));
    const auto display = [&](Rect region) {
        region = intersect(region, crop);
        if (region.empty()) return Rect{};
        const auto x = [&](int p) { return drawn_.left + MulDiv(p - crop.left, drawn_.width(), crop.width()); };
        const auto y = [&](int p) { return drawn_.top + MulDiv(p - crop.top, drawn_.height(), crop.height()); };
        const auto left = x(region.left), top = y(region.top);
        return Rect{left, top, std::max(left + 1, x(region.right)), std::max(top + 1, y(region.bottom))};
    };
    if (active_line_ && *active_line_ < result_.lines.size())
        pen.border(display(result_.lines[*active_line_].bounds), palette_.blue, 2);
    if (codes_ready_) {
        for (const auto& code : codes_) {
            const auto bounds = display(code.bounds);
            if (!bounds.empty()) pen.round_border(bounds.inflated(dip(2, dpi_)), dip(4, dpi_), palette_.blue);
        }
    }
    if (GetFocus() == preview_) {
        RECT client{};
        GetClientRect(preview_, &client);
        pen.border(rect(client).inflated(-1), palette_.blue, 2);
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void OcrWindow::select_line(Point cursor) {
    if (mode_ == OcrMode::Formula || worker_.joinable() || !drawn_.contains(cursor)) return;
    const auto pixel_offset = [](int offset, int pixels, int drawn) {
        return static_cast<int>(static_cast<int64_t>(offset) * pixels / drawn);
    };
    const Point source{preview_region_.left + pixel_offset(cursor.x - drawn_.left, preview_region_.width(), drawn_.width()),
                       preview_region_.top + pixel_offset(cursor.y - drawn_.top, preview_region_.height(), drawn_.height())};
    if (codes_ready_) {
        for (size_t index = 0; index < codes_.size(); ++index) {
            if (codes_[index].bounds.inflated(3).contains(source)) { show_codes(index); return; }
        }
    }
    for (size_t index = 0; index < line_offsets_.size(); ++index) {
        const auto& line = result_.lines[index];
        if (!line.bounds.contains(source)) continue;
        const auto start = line_offsets_[index];
        active_line_ = index;
        SendMessageW(text_, EM_SETSEL, start, start + line.text.size());
        SendMessageW(text_, EM_SCROLLCARET, 0, 0);
        SetFocus(text_);
        InvalidateRect(preview_, nullptr, FALSE);
        return;
    }
}

void OcrWindow::select_text_line() {
    if (line_offsets_.empty()) return;
    DWORD start{};
    SendMessageW(text_, EM_GETSEL, reinterpret_cast<WPARAM>(&start), 0);
    const auto next = std::upper_bound(line_offsets_.begin(), line_offsets_.end(), static_cast<size_t>(start));
    if (next == line_offsets_.begin()) return;
    const auto index = static_cast<size_t>(next - line_offsets_.begin() - 1);
    const auto center = handle_point(result_.lines[index].bounds, Handle::None);
    if (active_line_ == index && preview_region_.contains(center)) return;
    active_line_ = index;
    if (!preview_region_.contains(center)) {
        preview_center_ = center;
        layout_preview();
    } else InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::pan_preview(int steps) {
    if (!panoramic_ || !steps || preview_region_.empty()) return;
    auto center = handle_point(preview_region_, Handle::None);
    if (source_.height() > source_.width()) center.y += steps * std::max(1, preview_region_.height() / 4);
    else center.x += steps * std::max(1, preview_region_.width() / 4);
    preview_center_ = center;
    layout_preview();
}

void OcrWindow::show_progress() {
    const auto seconds = (GetTickCount64() - started_) / 1000;
    if (seconds < 2) return;
    wchar_t label[96]{};
    const auto format = mode_ == OcrMode::Formula ? prefs_.label(L"正在离线识别公式… %llu 秒", L"Recognizing formula offline… %llu s")
                                                    : prefs_.label(L"正在离线识字… %llu 秒", L"Recognizing text offline… %llu s");
    swprintf_s(label, format, seconds);
    SetWindowTextW(status_, label);
}

void OcrWindow::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
}

void OcrWindow::ready() {
    KillTimer(window_, progress_timer);
    if (worker_.joinable()) worker_.join();
    if (closing_) { PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    if (mode_ == OcrMode::Formula) {
        const auto engine_status = result_.status;
        const auto latex = engine_status == OcrStatus::Complete ? formula_latex(join_ocr_lines(result_.lines)) : std::wstring{};
        result_ = {};
        SendMessageW(text_, EM_SETREADONLY, FALSE, 0);
        SetWindowTextW(text_, latex.c_str());
        update_formula_preview();
        if (engine_status == OcrStatus::Unavailable)
            status(L"安装 Windows 离线识字语言包后可识别公式", L"Install a Windows OCR language pack to recognize formulas");
        else if (recognized_.empty()) status(L"可在右侧输入 LaTeX，或框选较小区域重试", L"Enter LaTeX, or try a smaller selection");
        else status(L"离线基础识别 · 请对照原图核对", L"Basic offline recognition · check against the source");
        return;
    }
    codes_ready_ = !codes_.empty();
    if (codes_ready_) {
        const std::wstring title = prefs_.label(L"码结果", L"Codes");
        SetWindowTextW(codes_button_, (title + L" (" + std::to_wstring(codes_.size()) + L")…").c_str());
        ShowWindow(codes_button_, SW_SHOWNA);
        layout();
    }
    if (result_.status == OcrStatus::Complete) recognized_ = join_ocr_lines(result_.lines);
    if (recognized_.empty()) {
        if (codes_ready_) {
            preview_center_ = handle_point(codes_.front().bounds, Handle::None);
            show_review();
            layout_preview();
            SetFocus(codes_button_);
            status(L"已找到二维码或条码", L"QR codes or barcodes found");
        } else if (result_.status == OcrStatus::Unavailable) {
            status(L"识字语言不可用。请在 Windows 安装对应的 OCR 语言包。",
                  L"OCR language unavailable. Install its Windows OCR language pack.");
        } else if (result_.status == OcrStatus::InputTooLarge) {
            status(L"图片太长，请分段框选后再试。", L"Image is too long. Select a smaller region and try again.");
        } else if (result_.status == OcrStatus::Complete) status(L"没有识别到文字或码。", L"No text or codes found.");
        else status(L"识字未完成，请重试。", L"Couldn't finish recognition. Try again.");
        return;
    }
    size_t offset = 0;
    line_offsets_.reserve(result_.lines.size());
    for (const auto& line : result_.lines) {
        line_offsets_.push_back(offset);
        offset += line.text.size() + 2;
    }
    SetWindowTextW(text_, recognized_.c_str());
    EnableWindow(copy_, TRUE);
    table_ready_ = result_.table.has_value();
    if (reviewing_) {
        if (table_ready_) {
            ShowWindow(copy_table_, SW_SHOWNA);
            layout();
            status(L"已识别表格 · 按住 Alt 复制 TSV", L"Table recognized · hold Alt to copy TSV");
        } else status(L"识字已完成", L"Recognition complete");
    } else {
        copy_result(false);
        if (review_long_ && (result_.lines.size() > 15 || table_ready_)) show_review();
    }
}

void OcrWindow::copy_result(bool selection) {
    if (recognized_.empty()) return;
    DWORD start{}, end{};
    if (selection) SendMessageW(text_, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto value = std::wstring_view(recognized_);
    bool copied;
    if (start < end && end <= value.size()) copied = copy_text(window_, value.substr(start, end - start));
    else if (mode_ == OcrMode::Formula) {
        const auto choice = std::clamp<LRESULT>(SendMessageW(formula_format_, CB_GETCURSEL, 0, 0), 0, 3);
        const auto wrapped = wrap_formula(value, static_cast<FormulaWrap>(choice));
        if (wrapped.empty()) return;
        copied = copy_text(window_, wrapped);
    } else copied = copy_text(window_, value);
    if (copied) {
        if (mode_ == OcrMode::Formula) status(L"LaTeX 已复制", L"LaTeX copied");
        else if (codes_ready_ && !reviewing_) status(L"文字已复制 · 可查看码结果", L"Text copied · codes are available");
        else status(L"文字已复制", L"Text copied");
        if (!reviewing_) SetTimer(window_, fade_timer, 2200, nullptr);
    } else {
        show_review();
        status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    }
}

void OcrWindow::copy_table() {
    if (!table_ready_) return;
    const bool tsv = GetKeyState(VK_MENU) < 0;
    const auto text = format_ocr_table(*result_.table, tsv ? OcrTableFormat::Tsv : OcrTableFormat::Markdown);
    if (!copy_text(window_, text)) status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    else if (tsv) status(L"已复制 TSV 表格", L"TSV table copied");
    else status(L"已复制 Markdown 表格", L"Markdown table copied");
}

void OcrWindow::update_formula_preview() {
    if (mode_ != OcrMode::Formula || worker_.joinable()) return;
    const int length = std::clamp(GetWindowTextLengthW(text_), 0, formula_character_limit);
    std::wstring source(static_cast<size_t>(length) + 1, L'\0');
    const auto read = GetWindowTextW(text_, source.data(), length + 1);
    source.resize(static_cast<size_t>(read));
    if (source == recognized_) return;
    recognized_ = std::move(source);
    math_.set_source(recognized_);
    EnableWindow(copy_, !recognized_.empty());
}

void OcrWindow::show_codes(std::optional<size_t> index) {
    if (closing_ || !codes_ready_ || (index && *index >= codes_.size())) return;
    KillTimer(window_, fade_timer);
    SetForegroundWindow(window_);
    auto choices = std::span<const BarcodeHit>{codes_};
    if (index) choices = choices.subspan(*index, 1);
    RECT button{};
    GetWindowRect(codes_button_, &button);
    const auto anchor = index ? screen_cursor() : point(POINT{button.left, button.bottom});
    const auto owner = window_;
    const auto is_current = [owner, identity = reinterpret_cast<LONG_PTR>(this)] {
        return GetWindowLongPtrW(owner, GWLP_USERDATA) == identity;
    };
    const auto choice = choose_barcode_action(owner, anchor, choices, prefs_.chinese());
    if (!is_current() || closing_ || choice.command == BarcodeCommand::None) return;
    const bool done = run_barcode_action(owner, choice);
    if (!is_current() || closing_) return;
    if (choice.command == BarcodeCommand::Open) {
        if (!done) status(L"无法打开链接", L"Could not open link");
    } else if (done) {
        status(L"码内容已复制", L"Code copied");
        if (reviewing_) {
            preview_center_ = handle_point(codes_[index.value_or(choice.index)].bounds, Handle::None);
            active_line_.reset();
            layout_preview();
        }
    } else status(L"无法写入剪贴板", L"Could not write to clipboard");
}

void OcrWindow::close() {
    if (closing_) return;
    closing_ = true;
    KillTimer(window_, fade_timer);
    KillTimer(window_, progress_timer);
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool OcrWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        if (formula_format_ && SendMessageW(formula_format_, CB_GETDROPPEDSTATE, 0, 0))
            SendMessageW(formula_format_, CB_SHOWDROPDOWN, FALSE, 0);
        else close();
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == 'C' && GetKeyState(VK_CONTROL) < 0) {
        copy_result(message.hwnd == text_);
        return true;
    }
    if (mode_ == OcrMode::Formula && message.message == WM_KEYDOWN && message.wParam == VK_RETURN &&
        GetKeyState(VK_CONTROL) < 0) { copy_result(false); return true; }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT OcrWindow::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case recognition_ready: ready(); return 0;
    case WM_CLOSE: close(); return 0;
    case WM_TIMER:
        if (wp == fade_timer) close();
        if (wp == progress_timer) show_progress();
        return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        const auto work = work_area(handle_point(rect(bounds), Handle::None));
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(dip(455, dpi_), work.width()),
            std::min(dip(reviewing_ ? 300 : 123, dpi_), work.height())};
        return 0;
    }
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
        const auto control = reinterpret_cast<HWND>(lp);
        auto brush = control == text_ ? field_ : background_;
        if (!brush) break;
        LOGBRUSH details{};
        GetObjectW(brush, sizeof(details), &details);
        SetTextColor(dc, rgb(palette_.ink));
        SetBkColor(dc, details.lbColor);
        return reinterpret_cast<LRESULT>(brush);
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == text_ && HIWORD(wp) == EN_CHANGE) update_formula_preview();
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp)) {
            case Button::Copy: copy_result(false); return 0;
            case Button::CopyTable: copy_table(); return 0;
            case Button::Codes: show_codes(); return 0;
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
    if (message == WM_LBUTTONUP) {
        if (self.panoramic_) SetFocus(window);
        self.select_line({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    }
    if (self.panoramic_ && (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL)) {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        self.wheel_remainder_ += message == WM_MOUSEWHEEL ? -delta : delta;
        self.pan_preview(self.wheel_remainder_ / WHEEL_DELTA);
        self.wheel_remainder_ %= WHEEL_DELTA;
        return 0;
    }
    if (self.panoramic_ && message == WM_GETDLGCODE) return DLGC_WANTARROWS;
    if (message == WM_KEYDOWN) {
        if (wp == VK_DOWN || wp == VK_RIGHT) { self.pan_preview(1); return 0; }
        if (wp == VK_UP || wp == VK_LEFT) { self.pan_preview(-1); return 0; }
    }
    if (message == WM_SIZE || message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(window, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, preview_proc, id);
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK OcrWindow::text_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, text_proc, id);
    const auto result = DefSubclassProc(window, message, wp, lp);
    if (message == WM_KEYUP || message == WM_LBUTTONUP)
        reinterpret_cast<OcrWindow*>(custom)->select_text_line();
    return result;
}

} // namespace wsnip::win
