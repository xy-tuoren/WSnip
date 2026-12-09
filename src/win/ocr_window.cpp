#include "win/ocr_window.hpp"
#include "win/barcode_actions.hpp"
#include "core/collage.hpp"
#include "core/formula.hpp"
#include "win/result_window_frame.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <windowsx.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Ocr";
constexpr UINT_PTR fade_timer = 1;
enum Button { Copy = 1, Review, Close, CopyTable, Codes, FormulaFormat, Engine, Recognize, PinWindow };

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<BYTE>(value.r * 255), static_cast<BYTE>(value.g * 255), static_cast<BYTE>(value.b * 255));
}

void place(HWND window, Rect area) {
    SetWindowPos(window, nullptr, area.left, area.top, std::max(1, area.width()), std::max(1, area.height()), SWP_NOACTIVATE | SWP_NOZORDER);
}

Rect compact_frame(Point anchor, int dpi) {
    const auto area = work_area(anchor);
    const int width = std::min(area.width(), dip(478, dpi));
    const int height = std::min(area.height(), dip(123, dpi));
    const int edge = dip(18, dpi);
    const int left = std::max(area.left, area.right - width - edge);
    const int top = std::max(area.top, area.bottom - height - edge);
    return {left, top, left + width, top + height};
}
} // namespace

OcrWindow::OcrWindow(HWND host, const Preferences& prefs, BriefNotice& notice, OcrMode mode, ReviewAction review_action)
    : host_(host), prefs_(prefs), notice_(notice), mode_(mode), review_action_(std::move(review_action)) {}

OcrWindow::~OcrWindow() {
    if (reviewing_ && !closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
}

bool OcrWindow::wants_review(const Preferences& prefs, const Image& image, Point anchor, bool alternate, OcrMode mode) {
    if (mode == OcrMode::Formula) return true;
    const auto monitor = monitor_bounds(anchor);
    return review_ocr(prefs.ocr_presentation, {image.width(), image.height()}, {monitor.width(), monitor.height()}, alternate);
}

bool OcrWindow::open(Image image, Point anchor, bool alternate) {
    if (image.empty() || (!window_ && !create(anchor))) return false;
    const bool review = wants_review(prefs_, image, anchor, alternate, mode_);
    const bool review_long = prefs_.ocr_presentation == OcrPresentation::Automatic && !alternate && !review;
    present(std::make_shared<const Image>(std::move(image)), anchor, review, review_long);
    return true;
}

bool OcrWindow::create(Point anchor) {
    if (!graphics_.open()) return false;
    const bool formula = mode_ == OcrMode::Formula;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.hInstance = instance;
    type.lpfnWndProc = dispatch;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = window_class;
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    dpi_ = monitor_dpi(anchor);
    const auto frame = compact_frame(anchor, dpi_);
    const auto title = formula ? prefs_.label(L"WSnip 公式识别", L"WSnip Formula Recognition")
                               : prefs_.label(L"WSnip 识字", L"WSnip OCR");
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, title,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        frame.left, frame.top, frame.width(), frame.height(),
        host_, nullptr, instance, this);
    if (!window_) return false;
    set_excluded_from_capture(window_);
    const auto child = [&](const wchar_t* kind, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0) {
        return CreateWindowExW(extended, kind, label, WS_CHILD | style, 0, 0, 1, 1, window_,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    engine_label_ = child(L"STATIC", prefs_.label(L"引擎", L"Engine"), SS_CENTERIMAGE);
    engine_ = child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS, Button::Engine);
    recognize_ = child(L"BUTTON", prefs_.label(L"重识", L"Recognize again"), WS_TABSTOP, Button::Recognize);
    if (!pin_.create(window_, Button::PinWindow, formula ? ResultWindowKind::Formula : ResultWindowKind::Ocr, prefs_)) return false;
    source_label_ = child(L"STATIC", prefs_.label(L"原图", L"Source image"), SS_CENTERIMAGE | SS_ENDELLIPSIS);
    preview_ = child(L"STATIC", prefs_.label(L"原图预览", L"Source preview"), SS_NOTIFY);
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
    if (!engine_label_ || !engine_ || !recognize_ || !source_label_ || !preview_ || !text_label_ || !text_ ||
        !status_ || !copy_ || !copy_table_ || !codes_button_ || !review_ || !close_ ||
        (formula && (!formula_label_ || !formula_format_label_ || !formula_format_ || !math_.attach(formula_preview_, graphics_))) ||
        !SetWindowSubclass(preview_, preview_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(text_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    appearance();
    return true;
}

void OcrWindow::present(std::shared_ptr<const Image> image, Point anchor, bool review, bool review_long,
                        std::optional<RecognitionResult> seed) {
    closing_ = false;
    anchor_ = anchor;
    review_long_ = review_long;
    cancel_fade();
    source_ = std::move(image);
    seed_ = std::move(seed);
    clear_result();
    if (review || reviewing_) show_review();
    else {
        const auto frame = compact_frame(anchor, monitor_dpi(anchor));
        moving_to_anchor_ = true;
        SetWindowPos(window_, nullptr, frame.left, frame.top, frame.width(), frame.height(),
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        moving_to_anchor_ = false;
        layout();
    }
    if (worker_.joinable()) {
        // Replace only the queued request. The worker owns its image until it acknowledges cancellation.
        restart_pending_ = true;
        worker_.request_stop();
        status(L"正在切换到新截图…", L"Switching to the new capture…");
        update_engine_button();
    } else start_next_recognition();
}

void OcrWindow::clear_result() {
    const int width = source_->width(), height = source_->height();
    panoramic_ = height >= 3LL * width || width >= 3LL * height;
    SetWindowTextW(source_label_, panoramic_ ? prefs_.label(L"原图 · 滚轮或方向键查看", L"Source image · scroll or use arrows")
                                            : prefs_.label(L"原图", L"Source image"));
    const auto style = GetWindowLongPtrW(preview_, GWL_STYLE);
    SetWindowLongPtrW(preview_, GWL_STYLE, panoramic_ ? style | WS_TABSTOP : style & ~WS_TABSTOP);
    preview_center_ = {};
    wheel_remainder_ = 0;
    proxy_ = {};
    proxy_region_ = {};
    surface_.bitmap.Reset();
    recognized_ = {};
    result_ = {};
    line_offsets_.clear();
    active_line_.reset();
    codes_.clear();
    codes_scanned_ = codes_ready_ = table_ready_ = false;
    SendMessageW(engine_, CB_SETCURSEL, 0, 0);
    SetWindowTextW(text_, L"");
    SendMessageW(text_, EM_EMPTYUNDOBUFFER, 0, 0);
    if (mode_ == OcrMode::Formula) math_.set_source({});
    EnableWindow(copy_, FALSE);
    ShowWindow(copy_table_, SW_HIDE);
    ShowWindow(codes_button_, SW_HIDE);
}

OcrWindow& OcrWindow::request_review() {
    if (!reviewing_ && !closing_) {
        if (review_action_) return review_action_(*this);
        show_review();
    }
    return *this;
}

void OcrWindow::review_from(OcrWindow& compact) {
    std::optional<RecognitionResult> seed;
    if (!compact.recognized_.empty() || compact.codes_ready_)
        seed = RecognitionResult{compact.result_, {}, compact.codes_, compact.codes_scanned_};
    present(compact.source_, compact.anchor_, true, false, std::move(seed));
    compact.close();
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
    for (auto control : {engine_label_, engine_, recognize_, source_label_, preview_, text_label_, text_, status_,
                         copy_, copy_table_, codes_button_, review_, close_, pin_.control()})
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
    const bool footer_row = reviewing_ && !formula && next_right - edge >= dip(330, dpi_);
    const int status_top = footer_row ? footer : reviewing_ ? footer - gap - height : edge;
    place(status_, {edge, status_top, footer_row ? next_right : right, status_top + height});
    if (!reviewing_) return;
    const int middle = area.right / 2;
    const int engine_left = edge + dip(58, dpi_);
    const int button_limit = (right - edge) / 3;
    const int pin_left = right - std::min(dip(110, dpi_), button_limit);
    const int recognize_right = pin_left - gap;
    const int recognize_left = recognize_right - std::min(dip(138, dpi_), button_limit);
    place(engine_label_, {edge, edge, engine_left - gap, edge + height});
    place(engine_, {engine_left, edge, std::max(engine_left + 1, recognize_left - gap), edge + dip(245, dpi_)});
    place(recognize_, {recognize_left, edge, recognize_right, edge + height});
    place(pin_.control(), {pin_left, edge, right, edge + height});
    const int labels = edge + height + gap;
    const int top = labels + dip(24, dpi_);
    const int bottom = (footer_row ? footer : status_top) - gap;
    place(source_label_, {edge, labels, middle - gap, top});
    place(preview_, {edge, top, middle - gap, bottom});
    int code_top = labels;
    if (formula) {
        const int preview_bottom = top + std::max(dip(35, dpi_), (bottom - top) * 2 / 5);
        const int format_left = edge + dip(90, dpi_);
        place(formula_format_label_, {edge, footer, format_left - gap, footer + height});
        place(formula_format_, {format_left, footer, std::max(format_left + 1, std::min(next_right, format_left + dip(132, dpi_))),
                                footer + dip(145, dpi_)});
        place(formula_label_, {middle + gap, labels, right, top});
        place(formula_preview_, {middle + gap, top, right, preview_bottom});
        code_top = preview_bottom + gap;
    }
    place(text_label_, {middle + gap, code_top, right, code_top + dip(24, dpi_)});
    place(text_, {middle + gap, code_top + dip(24, dpi_), right, bottom});
    layout_preview();
}

void OcrWindow::show_review() {
    const bool visible_review = reviewing_ && IsWindowVisible(window_);
    reviewing_ = true;
    reload_pin();
    cancel_fade();
    if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
    if (visible_review) {
        follow_result_window_screen(window_, anchor_, pin_.kind(), dpi_, placement_frame_, moving_to_anchor_);
    } else {
        const auto frame = resolve_result_window_frame(work_area(anchor_), monitor_dpi(anchor_), {920, 565}, {455, 300},
                                                       load_result_window_frame(pin_.kind()));
        SetWindowLongPtrW(window_, GWL_STYLE, GetWindowLongPtrW(window_, GWL_STYLE) | WS_THICKFRAME | WS_MAXIMIZEBOX);
        moving_to_anchor_ = true;
        SetWindowPos(window_, nullptr, frame.left, frame.top, frame.width(), frame.height(),
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        moving_to_anchor_ = false;
        RECT current{};
        placement_frame_ = GetWindowRect(window_, &current) ? rect(current) : frame;
    }
    ShowWindow(review_, SW_HIDE);
    refresh_engines();
    for (auto control : {engine_label_, engine_, recognize_, pin_.control(), source_label_, preview_, text_label_, text_, copy_})
        ShowWindow(control, SW_SHOWNA);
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

void OcrWindow::reload_pin() {
    if (reviewing_ && !closing_) pin_.reload();
}

void OcrWindow::layout_preview() {
    if (!source_) return;
    RECT client{};
    GetClientRect(preview_, &client);
    const auto viewport = rect(client).inflated(-dip(5, dpi_));
    preview_region_ = ocr_preview_region({source_->width(), source_->height()}, {viewport.width(), viewport.height()}, preview_center_);
    drawn_ = aspect_fit_rect(viewport, {preview_region_.width(), preview_region_.height()});
    InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::paint_preview() {
    if (drawn_.empty() || !surface_.open(graphics_, preview_, proxy_, false)) return;
    const auto crop = preview_region_;
    const auto fit = aspect_fit_rect({0, 0, std::min({1440, drawn_.width(), crop.width()}),
                                            std::min({1080, drawn_.height(), crop.height()})}, {crop.width(), crop.height()});
    if (crop != proxy_region_ || proxy_.width() != fit.width() || proxy_.height() != fit.height()) {
        proxy_ = sample_collage_image(*source_, crop, {fit.width(), fit.height()});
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
    if (mode_ == OcrMode::Formula || !drawn_.contains(cursor)) return;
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
    if (source_->height() > source_->width()) center.y += steps * std::max(1, preview_region_.height() / 4);
    else center.x += steps * std::max(1, preview_region_.width() / 4);
    preview_center_ = center;
    layout_preview();
}

void OcrWindow::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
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
        if (mode_ == OcrMode::Formula) finish_copy(L"LaTeX 已复制", L"LaTeX copied");
        else if (codes_ready_ && !reviewing_) status(L"文字已复制 · 可查看码结果", L"Text copied · codes are available");
        else finish_copy(L"文字已复制", L"Text copied");
        if (!reviewing_) {
            constexpr UINT duration = 2200;
            fade_deadline_ = GetTickCount64() + duration;
            SetTimer(window_, fade_timer, duration, nullptr);
        }
    } else {
        request_review().status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    }
}

void OcrWindow::copy_table() {
    if (!table_ready_) return;
    const bool tsv = GetKeyState(VK_MENU) < 0;
    const auto text = format_ocr_table(*result_.table, tsv ? OcrTableFormat::Tsv : OcrTableFormat::Markdown);
    if (!copy_text(window_, text)) status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    else if (tsv) finish_copy(L"已复制 TSV 表格", L"TSV table copied");
    else finish_copy(L"已复制 Markdown 表格", L"Markdown table copied");
}

void OcrWindow::finish_copy(const wchar_t* zh, const wchar_t* en) {
    if (reviewing_ && mode_ == OcrMode::Text && !pin_.pinned()) {
        close();
        pin_.notify_copy(notice_, prefs_, zh, en);
    } else status(zh, en);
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
    cancel_fade();
    SetForegroundWindow(window_);
    auto choices = std::span<const BarcodeHit>{codes_};
    if (index) choices = choices.subspan(*index, 1);
    RECT button{};
    GetWindowRect(codes_button_, &button);
    const auto anchor = index ? screen_cursor() : point(POINT{button.left, button.bottom});
    const auto owner = window_;
    const auto is_current = [this, owner, source = source_] {
        return GetWindowLongPtrW(owner, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this) && source_ == source;
    };
    const auto choice = choose_barcode_action(owner, anchor, choices, prefs_.chinese());
    if (!is_current() || closing_ || choice.command == BarcodeCommand::None) return;
    const bool done = run_barcode_action(owner, choice);
    if (!is_current() || closing_) return;
    if (choice.command == BarcodeCommand::Open) {
        if (!done) status(L"无法打开链接", L"Could not open link");
    } else if (done) {
        finish_copy(L"码内容已复制", L"Code copied");
        if (closing_) return;
        if (reviewing_) {
            preview_center_ = handle_point(codes_[index.value_or(choice.index)].bounds, Handle::None);
            active_line_.reset();
            layout_preview();
        }
    } else status(L"无法写入剪贴板", L"Could not write to clipboard");
}

void OcrWindow::cancel_fade() {
    if (!fade_deadline_) return;
    fade_deadline_ = 0;
    KillTimer(window_, fade_timer);
}

void OcrWindow::close() {
    if (closing_) return;
    if (reviewing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    closing_ = true;
    restart_pending_ = false;
    seed_.reset();
    cancel_fade();
    KillTimer(window_, progress_timer);
    if (reviewing_) pin_.activation_changed(false);
    pin_.await_activation();
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool OcrWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {engine_, formula_format_}) {
            if (combo && SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
                SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
                return true;
            }
        }
        close();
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
    case WM_ACTIVATE:
        if (reviewing_ && !closing_) pin_.activation_changed(LOWORD(wp) != WA_INACTIVE && !HIWORD(wp));
        break;
    case WM_ACTIVATEAPP:
        if (!wp && reviewing_ && !closing_) pin_.activation_changed(false);
        break;
    case WM_TIMER:
        if (wp == fade_timer && fade_deadline_ && GetTickCount64() >= fade_deadline_) close();
        if (wp == progress_timer) show_progress();
        if (wp == ResultWindowPin::dismiss_timer && pin_.should_dismiss()) close();
        return 0;
    case WM_SIZE: layout(); return 0;
    case WM_EXITSIZEMOVE:
        if (reviewing_ && !closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
        return 0;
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
        if (!moving_to_anchor_) place(window_, rect(*reinterpret_cast<const RECT*>(lp)));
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
        if (reinterpret_cast<HWND>(lp) == engine_) {
            if (HIWORD(wp) == CBN_DROPDOWN) refresh_engines();
            if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_SELENDCANCEL) engine_changed();
        }
        if (reinterpret_cast<HWND>(lp) == text_ && HIWORD(wp) == EN_CHANGE) update_formula_preview();
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp)) {
            case Button::Copy: copy_result(false); return 0;
            case Button::CopyTable: copy_table(); return 0;
            case Button::Codes: show_codes(); return 0;
            case Button::Review: request_review(); return 0;
            case Button::Recognize: recognize_again(); return 0;
            case Button::PinWindow:
                if (!pin_.toggle()) status(L"无法保存窗口置顶状态。", L"Couldn't save the window pin setting.");
                else if (pin_.pinned()) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_, true);
                return 0;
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
