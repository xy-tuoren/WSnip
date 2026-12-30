#include "win/ocr_window.hpp"
#include "win/language_picker.hpp"
#include "win/barcode_actions.hpp"
#include "win/messages.hpp"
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

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<BYTE>(value.r * 255), static_cast<BYTE>(value.g * 255), static_cast<BYTE>(value.b * 255));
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

OcrWindow::OcrWindow(HWND host, Preferences& prefs, BriefNotice& notice, OcrTextFlow& preferred_flow,
                     OcrMode mode, ReviewAction review_action)
    : host_(host), prefs_(prefs), notice_(notice), preferred_flow_(preferred_flow), mode_(mode),
      review_action_(std::move(review_action)),
      editor_font_(mode == OcrMode::Formula ? ResultWindowKind::Formula : ResultWindowKind::Ocr) {}

OcrWindow::~OcrWindow() {
    if (reviewing_ && !closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    stop_speech();
    translation_worker_.request_stop();
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    if (translation_worker_.joinable()) translation_worker_.join();
    if (accessibility_) {
        for (const auto control : {engine_, text_, from_, to_, services_, translation_edit_})
            if (control) accessibility_->ClearHwndProps(control, msaa::client_id, CHILDID_SELF, &msaa::name, 1);
    }
    if (tips_ && IsWindow(tips_)) DestroyWindow(tips_);
    if (window_) DestroyWindow(window_);
    if (detail_font_) DeleteObject(detail_font_);
    if (card_font_) DeleteObject(card_font_);
    if (heading_font_) DeleteObject(heading_font_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
}

void OcrWindow::place(HWND window, Rect area) {
    SetWindowPos(window, nullptr, area.left, area.top, std::max(1, area.width()), std::max(1, area.height()), SWP_NOACTIVATE | SWP_NOZORDER);
}

HWND OcrWindow::create_child(const wchar_t* kind, const wchar_t* label, DWORD style, int id, DWORD extended) {
    return CreateWindowExW(extended, kind, label, WS_CHILD | style, 0, 0, 1, 1, window_,
                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

OcrReviewDecision OcrWindow::presentation(const Preferences& prefs, const Image& image, Point anchor, bool alternate,
                                          OcrMode mode, int source_dpi, bool scrolling_capture, bool force_copy) {
    if (mode == OcrMode::Formula) return {true, false};
    const auto monitor = monitor_bounds(anchor);
    const int target_dpi = monitor_dpi(anchor);
    const int image_dpi = source_dpi > 0 ? source_dpi : target_dpi;
    return review_ocr(force_copy ? OcrPresentation::Copy : prefs.ocr_presentation, {image.width(), image.height()}, image_dpi,
                      {monitor.width(), monitor.height()}, target_dpi, scrolling_capture, alternate, prefs.ocr_auto_review);
}

bool OcrWindow::open(Image image, Point anchor, bool alternate, int source_dpi, bool scrolling_capture, bool force_copy) {
    if (image.empty()) return false;
    return open(std::make_shared<const Image>(std::move(image)), anchor, alternate, source_dpi, scrolling_capture, force_copy);
}

bool OcrWindow::open(std::shared_ptr<const Image> image, Point anchor, bool alternate, int source_dpi,
                     bool scrolling_capture, bool force_copy) {
    if (!image || image->empty() || (!window_ && !create(anchor))) return false;
    const auto decision = presentation(prefs_, *image, anchor, alternate, mode_, source_dpi, scrolling_capture, force_copy);
    present(std::move(image), anchor, source_dpi, decision.opens_review, decision.review_result);
    return true;
}

bool OcrWindow::open_translation(Image image, Point anchor, std::optional<ScreenshotTranslationReview> seed) {
    if (image.empty()) return false;
    return open_translation(std::make_shared<const Image>(std::move(image)), anchor, std::move(seed), 0);
}

bool OcrWindow::open_translation(std::shared_ptr<const Image> image, Point anchor,
                                 std::optional<ScreenshotTranslationReview> seed, int source_dpi) {
    if (mode_ != OcrMode::Text || !image || image->empty() || (!window_ && !create(anchor))) return false;
    if (!translation_edit_ && !create_translation()) return false;
    present(std::move(image), anchor, source_dpi, true, false, {}, true, std::move(seed));
    return true;
}

std::optional<OcrWindow::OriginalImage> OcrWindow::original_image() const {
    if (!reviewing_ || closing_ || !source_) return {};
    return OriginalImage{source_, anchor_, source_dpi_};
}

bool OcrWindow::create(Point anchor) {
    if (!graphics_.open()) return false;
    const bool formula = mode_ == OcrMode::Formula;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.hInstance = instance;
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    type.hIconSm = type.hIcon;
    type.lpfnWndProc = dispatch;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.lpszClassName = window_class;
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    dpi_ = monitor_dpi(anchor);
    const auto frame = compact_frame(anchor, dpi_);
    const auto title = formula ? prefs_.label(L"WSnip 公式识别", L"WSnip Formula Recognition")
                               : prefs_.label(L"WSnip 识字", L"WSnip OCR");
    window_ = CreateWindowExW(0, window_class, title,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        frame.left, frame.top, frame.width(), frame.height(),
        host_, nullptr, instance, this);
    if (!window_) return false;
    review_title_ = create_child(WC_STATICW, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
    if (!review_title_) return false;
    engine_label_ = create_child(L"STATIC", prefs_.label(L"引擎", L"Engine"), SS_CENTERIMAGE);
    engine_ = create_child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS, Button::Engine);
    recognize_ = create_child(L"BUTTON", prefs_.label(L"重识", L"Recognize again"), WS_TABSTOP, Button::Recognize);
    review_settings_ = create_child(L"BUTTON", prefs_.label(L"设置…", L"Settings…"), WS_TABSTOP, Button::ReviewSettings);
    dark_appearance_ = create_child(L"BUTTON", prefs_.label(L"深色外观", L"Dark mode"),
                                    WS_TABSTOP | BS_CHECKBOX | BS_PUSHLIKE, Button::DarkAppearance);
    if (!pin_.create(window_, Button::PinWindow, formula ? ResultWindowKind::Formula : ResultWindowKind::Ocr, prefs_)) return false;
    source_label_ = create_child(L"STATIC", prefs_.label(L"原图", L"Source image"), SS_CENTERIMAGE | SS_ENDELLIPSIS);
    preview_ = create_child(L"STATIC", prefs_.label(L"原图预览", L"Source preview"), SS_NOTIFY);
    pin_image_ = create_child(L"BUTTON", prefs_.label(L"贴原图", L"Pin image"), WS_TABSTOP, Button::PinImage);
    if (formula) {
        formula_label_ = create_child(L"STATIC", prefs_.label(L"公式预览", L"Formula preview"), SS_CENTERIMAGE);
        formula_preview_ = create_child(L"STATIC", prefs_.label(L"公式预览 · 方向键滚动", L"Formula preview · arrow keys scroll"),
            SS_NOTIFY | WS_TABSTOP | WS_HSCROLL | WS_VSCROLL);
    } else {
        source_hint_ = create_child(L"STATIC", prefs_.label(L"点选文字行后按 Ctrl+C 复制", L"Click a line, then press Ctrl+C"),
                                    SS_CENTERIMAGE | SS_RIGHT | SS_NOPREFIX);
        source_counts_ = create_child(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX | SS_NOTIFY);
        recognize_formula_ = create_child(L"BUTTON", L"LaTeX…", WS_TABSTOP, Button::RecognizeFormula);
        merge_paragraphs_ = create_child(L"BUTTON", prefs_.label(L"合并段落", L"Merge paragraphs"),
                                        WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, Button::MergeParagraphs);
        translation_toggle_ = create_child(L"BUTTON", prefs_.label(L"翻译对照", L"Translation pane"),
                                           WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, Button::TranslationPane);
        read_source_ = create_child(L"BUTTON", prefs_.label(L"朗读原文", L"Read source"), WS_TABSTOP, Button::ReadSource);
        copy_source_part_ = create_child(L"BUTTON", prefs_.label(L"复制识别原文", L"Copy recognized text"),
                                         WS_TABSTOP, Button::CopySourcePart);
    }
    text_label_ = create_child(L"STATIC", formula ? prefs_.label(L"LaTeX 源码", L"LaTeX source")
                                         : prefs_.label(L"原文", L"Source"), SS_CENTERIMAGE);
    text_ = create_child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                         (formula ? 0 : ES_WANTRETURN));
    if (formula) {
        SendMessageW(text_, EM_SETLIMITTEXT, formula_character_limit, 0);
        formula_format_label_ = create_child(L"STATIC", prefs_.label(L"复制格式", L"Copy format"), SS_CENTERIMAGE);
        formula_format_ = create_child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS,
            Button::FormulaFormat);
        for (const auto format : formula_wrap_labels(prefs_))
            SendMessageW(formula_format_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(format));
    } else SendMessageW(text_, EM_SETLIMITTEXT, 2 * 1024 * 1024, 0);
    status_ = create_child(L"STATIC", L"", WS_VISIBLE | SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOTIFY | SS_NOPREFIX);
    copy_ = create_child(L"BUTTON", formula ? prefs_.label(L"复制 LaTeX", L"Copy LaTeX")
                                    : prefs_.label(L"复制全文", L"Copy all"), WS_TABSTOP, Button::Copy);
    copy_table_ = create_child(L"BUTTON", prefs_.label(L"复制表格", L"Copy table"), WS_TABSTOP, Button::CopyTable);
    codes_button_ = create_child(L"BUTTON", prefs_.label(L"码结果…", L"Codes…"), WS_TABSTOP, Button::Codes);
    review_ = create_child(L"BUTTON", prefs_.label(L"改看双栏", L"Open review"), WS_VISIBLE | WS_TABSTOP, Button::Review);
    close_ = create_child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_VISIBLE | WS_TABSTOP, Button::Close);
    if (!engine_label_ || !engine_ || !recognize_ || !review_settings_ || !dark_appearance_ || !source_label_ || !preview_ || !pin_image_ || !text_label_ || !text_ ||
        !status_ || !copy_ || !copy_table_ || !codes_button_ || !review_ || !close_ ||
        (formula ? (!formula_label_ || !formula_format_label_ || !formula_format_ || !math_.attach(formula_preview_, graphics_))
                 : (!recognize_formula_ || !merge_paragraphs_ || !translation_toggle_ || !source_hint_ || !source_counts_ ||
                    !read_source_ || !copy_source_part_)) ||
        !SetWindowSubclass(preview_, preview_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(text_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    tips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            0, 0, 0, 0, window_, nullptr, instance, nullptr);
    for (const auto control : {review_settings_, dark_appearance_, pin_.control(), close_, status_, pin_image_,
                               recognize_, source_counts_, merge_paragraphs_, read_source_, copy_source_part_}) add_tip(control);
    msaa::create(accessibility_.GetAddressOf());
    name_selector(engine_, engine_label_);
    if (formula) name_selector(text_, text_label_);
    else if (accessibility_) accessibility_->SetHwndPropStr(text_, msaa::client_id, CHILDID_SELF, msaa::name,
                                                           prefs_.label(L"识字结果", L"Source text"));
    install_modern_combo_subclass(engine_, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    if (formula_format_) install_modern_combo_subclass(formula_format_, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    install_modern_edit_subclass(text_, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    appearance();
    return true;
}

void OcrWindow::present(std::shared_ptr<const Image> image, Point anchor, int source_dpi, bool review, bool review_result,
                        std::optional<RecognitionResult> seed, bool translation_entry,
                        std::optional<ScreenshotTranslationReview> translation) {
    closing_ = false;
    const bool leaving_translation = std::exchange(screenshot_translation_entry_, translation_entry) && !translation_entry;
    text_flow_ = translation_entry ? OcrTextFlow::Paragraphs : preferred_flow_;
    anchor_ = anchor;
    source_dpi_ = source_dpi > 0 ? source_dpi : monitor_dpi(anchor);
    review_result_ = review_result;
    review_when_ready_ = false;
    EnableWindow(review_, TRUE);
    cancel_fade();
    source_ = std::move(image);
    seed_ = std::move(seed);
    translation_seed_ = std::move(translation);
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
    if ((translation_entry && !translation_visible_) || (leaving_translation && translation_visible_)) toggle_translation();
    if (translation_entry && !translation_seed_) {
        set_language_choice(from_, 0);
        set_language_choice(to_, prefs_.translation_target_choice(), prefs_.translation_style);
        layout();
        automatic_translation_ = AutomaticTranslation::AfterRecognition;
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
    stop_speech();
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
    remote_transcript_ = {};
    result_ = {};
    line_offsets_.clear();
    active_line_.reset();
    draft_matches_recognition_ = false;
    codes_.clear();
    codes_scanned_ = codes_ready_ = table_ready_ = false;
    SendMessageW(engine_, CB_SETCURSEL, 0, 0);
    setting_recognized_text_ = true;
    SetWindowTextW(text_, L"");
    setting_recognized_text_ = false;
    SendMessageW(text_, EM_EMPTYUNDOBUFFER, 0, 0);
    invalidate_translation();
    sync_text_flow_control();
    if (mode_ == OcrMode::Formula) {
        math_.set_source({});
        SendMessageW(formula_format_, CB_SETCURSEL, static_cast<int>(prefs_.formula_wrap), 0);
    }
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
    if (compact.worker_.joinable() && compact.using_remote_) {
        // Let the cloud request finish before moving its result into an existing review window.
        compact.review_when_ready_ = true;
        EnableWindow(compact.review_, FALSE);
        compact.status(L"识字完成后打开双栏…", L"Opening review when OCR finishes…");
        return;
    }
    auto seed = std::exchange(compact.seed_, std::nullopt);
    if (!seed && (!compact.recognized_.empty() || compact.codes_ready_)) {
        seed = RecognitionResult{compact.result_, {}, compact.codes_, compact.codes_scanned_};
        if (!compact.remote_transcript_.empty())
            seed->remote = VisionResult{{TranslateStatus::Complete}, compact.remote_transcript_};
    }
    present(compact.source_, compact.anchor_, compact.source_dpi_, true, false, std::move(seed));
    compact.close();
}

void OcrWindow::appearance() {
    palette_ = Palette::load(prefs_.appearance);
    const auto theme = UiTheme::result(prefs_.appearance, prefs_.surface_style);
    if (background_) DeleteObject(background_);
    if (field_) DeleteObject(field_);
    const bool contrast = theme.contrast;
    const BOOL dark = theme.dark ? TRUE : FALSE;
    const auto bg = contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.canvas_bg);
    const auto field = contrast ? GetSysColor(COLOR_WINDOW) : to_colorref(theme.card_bg);
    background_ = CreateSolidBrush(bg);
    field_ = CreateSolidBrush(field);
    apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    for (HWND combo : {engine_, formula_format_, from_, to_, services_, result_services_, comparison_services_})
        update_modern_control_theme(combo, prefs_.appearance, prefs_.surface_style, true);
    for (HWND box : {text_, translation_edit_, comparison_edit_})
        update_modern_control_theme(box, prefs_.appearance, prefs_.surface_style, true);
    if (formula_preview_) apply_dark_scrollbars(formula_preview_, prefs_.appearance, prefs_.surface_style);
    SendMessageW(dark_appearance_, BM_SETCHECK, dark ? BST_CHECKED : BST_UNCHECKED, 0);
    const bool losing_focus = contrast && GetFocus() == dark_appearance_;
    EnableWindow(dark_appearance_, !contrast);
    if (losing_focus) SetFocus(GetNextDlgTabItem(window_, dark_appearance_, FALSE));
    const auto make_font = [&](int height, int weight) {
        return CreateFontW(-dip(height, dpi_), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, ui_font_family(prefs_.chinese()));
    };
    const auto font = make_font(12, FW_NORMAL);
    const auto heading = make_font(13, FW_BOLD);
    const auto card = make_font(12, FW_SEMIBOLD);
    const auto detail = make_font(contrast ? 12 : 11, FW_NORMAL);
    SendMessageW(review_title_, WM_SETFONT, reinterpret_cast<WPARAM>(heading), FALSE);
    for (auto control : {source_label_, text_label_, translation_label_})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(card), FALSE);
    for (auto control : {source_hint_, source_counts_})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(detail), FALSE);
    if (detail_font_) DeleteObject(detail_font_);
    if (card_font_) DeleteObject(card_font_);
    if (heading_font_) DeleteObject(heading_font_);
    heading_font_ = heading;
    card_font_ = card;
    detail_font_ = detail;
    if (tips_) SendMessageW(tips_, TTM_SETMAXTIPWIDTH, 0, dip(430, dpi_));
    for (auto control : {engine_label_, engine_, recognize_, review_settings_, dark_appearance_, preview_, pin_image_, recognize_formula_,
                         merge_paragraphs_, status_,
                         copy_, copy_table_, codes_button_, review_, close_, pin_.control(), translation_toggle_,
                         from_label_, from_, swap_languages_, to_label_, to_, service_label_, services_, translate_,
                         copy_translation_, read_source_, read_translation_, translation_settings_, copy_source_part_, copy_result_part_,
                         result_label_, result_services_, comparison_label_, comparison_services_, comparison_text_label_})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    editor_font_.apply(dpi_, {text_, translation_edit_, comparison_edit_});
    if (mode_ == OcrMode::Formula) {
        for (auto control : {formula_label_, formula_format_label_, formula_format_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        math_.appearance(palette_, D2D1::ColorF(GetRValue(field) / 255.0f, GetGValue(field) / 255.0f,
            GetBValue(field) / 255.0f), dpi_);
    }
    if (font_) DeleteObject(font_);
    font_ = font;
    RedrawWindow(window_, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
    InvalidateRect(preview_, nullptr, FALSE);
}

void OcrWindow::show_review() {
    const bool was_reviewing = reviewing_;
    const bool visible_review = reviewing_ && IsWindowVisible(window_);
    reviewing_ = true;
    reload_pin();
    cancel_fade();
    if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
    if (visible_review) {
        follow_result_window_screen(window_, anchor_, pin_.kind(), dpi_, placement_frame_, moving_to_anchor_);
    } else {
        const auto frame = resolve_result_window_frame(work_area(anchor_), monitor_dpi(anchor_), {854, 528}, {455, review_minimum_height},
                                                       load_result_window_frame(pin_.kind()));
        const auto style = GetWindowLongPtrW(window_, GWL_STYLE);
        SetWindowLongPtrW(window_, GWL_STYLE, (style & ~WS_CAPTION) | (integrated_frame & ~WS_MINIMIZEBOX));
        moving_to_anchor_ = true;
        SetWindowPos(window_, nullptr, frame.left, frame.top, frame.width(), frame.height(),
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        moving_to_anchor_ = false;
        RECT current{};
        placement_frame_ = GetWindowRect(window_, &current) ? rect(current) : frame;
    }
    ShowWindow(review_, SW_HIDE);
    ShowWindow(review_title_, SW_SHOWNA);
    refresh_engines();
    for (auto control : {engine_label_, engine_, recognize_, review_settings_, dark_appearance_, pin_.control(),
                         source_label_, preview_, pin_image_, text_label_, text_, copy_})
        ShowWindow(control, SW_SHOWNA);
    if (mode_ == OcrMode::Formula) {
        for (auto control : {formula_label_, formula_preview_, formula_format_label_, formula_format_}) ShowWindow(control, SW_SHOWNA);
    } else {
        show_source_counts(recognized_);
        SendMessageW(text_, EM_SETREADONLY, worker_.joinable(), 0);
        if (!was_reviewing && !screenshot_translation_entry_) {
            text_flow_ = preferred_flow_;
            if (!recognized_.empty() && !worker_.joinable()) reflow_text_result();
        }
        sync_text_flow_control();
        ShowWindow(merge_paragraphs_, SW_SHOWNA);
        ShowWindow(read_source_, SW_SHOWNA);
        ShowWindow(copy_source_part_, SW_SHOWNA);
        ShowWindow(translation_toggle_, SW_SHOWNA);
        ShowWindow(recognize_formula_, SW_SHOWNA);
    }
    if (table_ready_) {
        ShowWindow(copy_table_, SW_SHOWNA);
        status(L"已识别表格 · 按住 Alt 复制 TSV", L"Table recognized · hold Alt to copy TSV");
    }
    layout();
    SetForegroundWindow(window_);
    SetFocus(text_);
    pin_.watch_foreground();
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
    const auto theme = UiTheme::result(prefs_.appearance, prefs_.surface_style);
    const float scale = dpi_ / 96.0f;
    RECT client_r{};
    GetClientRect(preview_, &client_r);
    const Rect stage = rect(client_r).inflated(-1);
    Painter pen(target, graphics_);
    target.BeginDraw();
    target.Clear(theme.card_bg);
    const D2D1_COLOR_F stage_bg = theme.contrast ? theme.card_bg
                                : (theme.dark ? color(0xff1d222b) : color(0xfff1f4f9));
    pen.round(stage, 8.0f * scale, stage_bg);
    pen.round_border(stage, 8.0f * scale, theme.border_hairline, std::max(1.0f, 1.0f * scale));
    if (surface_.bitmap) {
        if (!theme.contrast) {
            pen.round(drawn_.inflated(std::max(1, dip(1, dpi_))).offset(0, std::max(1, dip(2, dpi_))),
                      3.0f * scale, color(theme.dark ? 0x48000000u : 0x180f1a2eu));
        }
        target.DrawBitmap(surface_.bitmap.Get(), box(drawn_));
        pen.border(drawn_, theme.border_strong, std::max(1.0f, 1.0f * scale));
    }
    const auto display = [&](Rect region) {
        region = intersect(region, crop);
        if (region.empty()) return Rect{};
        const auto x = [&](int p) { return drawn_.left + MulDiv(p - crop.left, drawn_.width(), crop.width()); };
        const auto y = [&](int p) { return drawn_.top + MulDiv(p - crop.top, drawn_.height(), crop.height()); };
        const auto left = x(region.left), top = y(region.top);
        return Rect{left, top, std::max(left + 1, x(region.right)), std::max(top + 1, y(region.bottom))};
    };
    if (active_line_ && *active_line_ < result_.lines.size()) {
        const auto hit = display(result_.lines[*active_line_].bounds);
        if (!hit.empty()) {
            pen.round(hit, 3.0f * scale, theme.active_soft_fill);
            pen.round_border(hit, 3.0f * scale, theme.accent, std::max(1.5f, 1.5f * scale));
        }
    }
    if (codes_ready_) {
        for (const auto& code : codes_) {
            const auto bounds = display(code.bounds);
            if (!bounds.empty()) pen.round_border(bounds.inflated(dip(2, dpi_)), 4.0f * scale, theme.accent, std::max(1.5f, 1.5f * scale));
        }
    }
    if (GetFocus() == preview_) {
        pen.round_border(stage.inflated(-1), 7.5f * scale, theme.accent, std::max(1.5f, 2.0f * scale));
    }
    if (FAILED(target.EndDraw())) surface_.reset();
}

void OcrWindow::paint_chrome(HDC dc) {
    RECT area{};
    GetClientRect(window_, &area);
    FillRect(dc, &area, background_ ? background_ : GetSysColorBrush(COLOR_WINDOW));
    const auto theme = UiTheme::result(prefs_.appearance, prefs_.surface_style);
    if (!reviewing_) return;
    for (const auto bounds : {image_card_, source_card_, result_card_}) {
        if (bounds.empty()) continue;
        const auto r = native(bounds);
        if (theme.contrast) FrameRect(dc, &r, GetSysColorBrush(COLOR_WINDOWFRAME));
        else draw_themed_card(dc, r, 9.0f, theme, dpi_, theme.canvas_bg, &ui_painter_, false);
    }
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
    if (!draft_matches_recognition_) return;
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
    if (!draft_matches_recognition_) return;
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

void OcrWindow::text_changed() {
    if (mode_ == OcrMode::Formula) { update_formula_preview(); return; }
    if (!reviewing_ || setting_recognized_text_) return;
    const auto length = static_cast<size_t>(GetWindowTextLengthW(text_));
    EnableWindow(copy_, length != 0);
    // Coalesce rapid edits, especially pastes into a long transcript.
    if (!length) show_source_counts({});
    else if (!SetTimer(window_, counts_timer, 100, nullptr)) show_source_counts(read_text(text_));
    const bool matches = !recognized_.empty() && length == recognized_.size() && read_text(text_) == recognized_;
    if (std::exchange(draft_matches_recognition_, matches) != matches) {
        layout_image_heading();
        active_line_.reset();
        InvalidateRect(preview_, nullptr, FALSE);
    }
    sync_text_flow_control();
    const bool had_translation = translation_ready() ||
        (translation_worker_.joinable() && !translation_worker_.get_stop_token().stop_requested());
    stop_speech();
    invalidate_translation();
    if (had_translation) status(L"原文已修改，可重新翻译。", L"Source changed. Translate again when ready.");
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

std::wstring OcrWindow::read_text(HWND edit) {
    const int length = GetWindowTextLengthW(edit);
    if (length == 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(edit, text.data(), length + 1)));
    return text;
}

std::wstring_view OcrWindow::selected_text(HWND edit, std::wstring_view text) {
    DWORD start{}, end{};
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    return start < end && end <= text.size() ? text.substr(start, end - start) : std::wstring_view{};
}

bool OcrWindow::copy_result(bool selection, bool used_offline_fallback) {
    const auto draft = reviewing_ ? read_text(text_) : std::wstring{};
    const auto original = std::wstring_view(reviewing_ ? draft : recognized_);
    const auto selected = selection ? selected_text(text_, original) : std::wstring_view{};
    std::wstring wrapped;
    auto format = prefs_.formula_wrap;
    const bool whole_formula = mode_ == OcrMode::Formula && selected.empty();
    if (whole_formula) {
        const auto choice = SendMessageW(formula_format_, CB_GETCURSEL, 0, 0);
        if (choice >= 0 && choice <= static_cast<int>(FormulaWrap::DisplayBrackets)) format = static_cast<FormulaWrap>(choice);
        wrapped = wrap_formula(original, format);
    }
    const auto value = !selected.empty() ? selected : mode_ == OcrMode::Formula ? std::wstring_view(wrapped) : original;
    if (value.empty()) return false;
    if (copy_text(window_, value)) {
        if (whole_formula) {
            const auto previous = std::exchange(prefs_.formula_wrap, format);
            const bool saved = previous == format || prefs_.save();
            if (!saved) prefs_.formula_wrap = previous;
            close();
            pin_.notify_copy(notice_, prefs_, saved ? L"LaTeX 已复制" : L"LaTeX 已复制 · 复制格式未保存",
                             saved ? L"LaTeX copied" : L"LaTeX copied · couldn't save the copy format");
        } else if (mode_ == OcrMode::Formula) status(L"已复制所选源码", L"Selected source copied");
        else if (used_offline_fallback) finish_copy(L"云识字失败 · 已离线识字并复制", L"Cloud OCR failed · copied offline result");
        else if (codes_ready_ && !reviewing_) status(L"文字已复制 · 可查看码结果", L"Text copied · codes are available");
        else finish_copy(L"文字已复制", L"Text copied");
        if (!reviewing_) {
            constexpr UINT duration = 2200;
            fade_deadline_ = GetTickCount64() + duration;
            SetTimer(window_, fade_timer, duration, nullptr);
        }
        return true;
    }
    request_review().status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
    return false;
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

bool OcrWindow::dismiss_copy_notice() {
    // Only a successful compact copy arms the timer. A new request, an
    // explicit review or an open code menu disarms it.
    if (!fade_deadline_ || reviewing_ || closing_ || worker_.joinable()) return false;
    close();
    return true;
}

void OcrWindow::close() {
    if (closing_) return;
    if (reviewing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
    closing_ = true;
    restart_pending_ = false;
    automatic_translation_ = AutomaticTranslation::None;
    seed_.reset();
    translation_seed_.reset();
    stop_speech();
    cancel_fade();
    KillTimer(window_, progress_timer);
    KillTimer(window_, counts_timer);
    if (reviewing_) pin_.activation_changed(false);
    pin_.await_activation();
    if (!reviewing_) {
        // The shadow can extend beyond the compact notice and remain on
        // screen through the first frame of the next capture.
        const BOOL disable = TRUE;
        DwmSetWindowAttribute(window_, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
    }
    ShowWindow(window_, SW_HIDE);
    worker_.request_stop();
    translation_worker_.request_stop();
    notify_closed();
}

void OcrWindow::notify_closed() {
    if (ready_to_release()) PostMessageW(host_, ocr_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool OcrWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (const auto zoom = result_font_zoom(message); reviewing_ && zoom) {
        if (!editor_font_.adjust(*zoom, dpi_, {text_, translation_edit_, comparison_edit_}))
            status(L"无法更改字号。", L"Couldn't change the text size.");
        return true;
    }
    if (panoramic_ && (message.message == WM_MOUSEWHEEL || message.message == WM_MOUSEHWHEEL) && WindowFromPoint(message.pt) == preview_) {
        SendMessageW(preview_, message.message, message.wParam, message.lParam);
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_TAB && GetKeyState(VK_CONTROL) >= 0 &&
        (message.hwnd == text_ || message.hwnd == translation_edit_ || message.hwnd == comparison_edit_)) {
        // Multiline edits normally consume Tab. Use it for native dialog navigation here.
        if (const auto next = GetNextDlgTabItem(window_, message.hwnd, GetKeyState(VK_SHIFT) < 0)) {
            SetFocus(next);
            return true;
        }
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {engine_, formula_format_, from_, to_, services_, result_services_, comparison_services_}) {
            if (combo && SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
                SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
                return true;
            }
        }
        close();
        return true;
    }
    if (message.message == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) {
        if (message.wParam == 'C') {
            if (message.hwnd == translation_edit_ || message.hwnd == comparison_edit_)
                copy_translation(true, message.hwnd == comparison_edit_);
            else copy_result(message.hwnd == text_);
            return true;
        }
        if (message.wParam == VK_RETURN) {
            if (translation_visible_ && screenshot_translation_entry_) start_translation();
            else if (translation_visible_ && translation_ready()) copy_translation(true);
            else copy_result(false);
            return true;
        }
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT OcrWindow::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case recognition_ready: ready(); return 0;
    case translation_chunk: drain_translation(); return 0;
    case ocr_translation_done: finish_translation(); return 0;
    case translation_speech_event: {
        const auto result = speech_.receive_events();
        if (result != SpeechEnd::Pending) set_speaking(SpeechPart::None);
        if (result == SpeechEnd::Failed) status(L"朗读失败。", L"Couldn't read the text aloud.");
        return 0;
    }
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
        if (wp == counts_timer && !closing_) show_source_counts(read_text(text_));
        if (wp == ResultWindowPin::dismiss_timer && pin_.should_dismiss()) close();
        return 0;
    case WM_NCCALCSIZE:
        if (reviewing_) return integrated_client(window_, wp, lp);
        break;
    case WM_NCHITTEST:
        if (reviewing_) return integrated_hit_test(window_, lp, dip(38, dpi_), dpi_);
        break;
    case WM_SIZE:
        if (!applying_dpi_frame_) layout();
        return 0;
    case WM_EXITSIZEMOVE:
        if (reviewing_ && !closing_) remember_result_window_frame(pin_.kind(), window_, dpi_, placement_frame_);
        return 0;
    case WM_GETMINMAXINFO: {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        const auto work = work_area(handle_point(rect(bounds), Handle::None));
        const int height = translation_visible_ ? translation_minimum_height : reviewing_ ? review_minimum_height : 123;
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(dip(455, dpi_), work.width()),
            std::min(dip(height, dpi_), work.height())};
        return 0;
    }
    case WM_DPICHANGED: {
        const bool changed = dpi_ != HIWORD(wp);
        dpi_ = HIWORD(wp);
        if (!moving_to_anchor_) {
            // SetWindowPos sends WM_SIZE before the new fonts are ready.
            const bool previous = std::exchange(applying_dpi_frame_, true);
            place(window_, rect(*reinterpret_cast<const RECT*>(lp)));
            applying_dpi_frame_ = previous;
        }
        if (changed) appearance();
        layout();
        return 0;
    }
    case appearance_changed: case WM_SYSCOLORCHANGE: case WM_THEMECHANGED: case WM_SETTINGCHANGE:
        if (status_ && !closing_) { appearance(); layout(); }
        break;
    case WM_ERASEBKGND:
        // One layout can move dozens of children. WM_PAINT already fills
        // the background and cards once for the resulting invalid region.
        return 1;
    case WM_PRINTCLIENT:
        if (wp) paint_chrome(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        if (const auto dc = BeginPaint(window_, &ps)) {
            paint_chrome(dc);
            EndPaint(window_, &ps);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        auto dc = reinterpret_cast<HDC>(wp);
        const auto control = reinterpret_cast<HWND>(lp);
        const bool on_card = reviewing_ && control != status_ && control != review_title_;
        auto brush = on_card ? field_ : background_;
        if (!brush) break;
        LOGBRUSH details{};
        GetObjectW(brush, sizeof(details), &details);
        const bool secondary = control == status_ || control == source_hint_ || control == source_counts_ || control == engine_label_;
        auto color = rgb(secondary ? palette_.muted : palette_.ink);
        if (control == translation_label_ && !high_contrast())
            color = to_colorref(UiTheme::result(prefs_.appearance, prefs_.surface_style).accent);
        SetTextColor(dc, color);
        SetBkColor(dc, details.lbColor);
        return reinterpret_cast<LRESULT>(brush);
    }
    case WM_NOTIFY:
        if (lp && tips_ && reinterpret_cast<const NMHDR*>(lp)->hwndFrom == tips_ &&
            reinterpret_cast<const NMHDR*>(lp)->code == TTN_GETDISPINFOW) {
            auto& tip = *reinterpret_cast<NMTTDISPINFOW*>(lp);
            const auto control = reinterpret_cast<HWND>(tip.hdr.idFrom);
            if (GetParent(control) == window_) {
                wchar_t text[512]{};
                GetWindowTextW(control, text, static_cast<int>(std::size(text)));
                tip_text_ = text;
                tip.lpszText = tip_text_.data();
            }
            return 0;
        }
        if (lp && reinterpret_cast<const NMHDR*>(lp)->code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            if (draw.dwDrawStage == CDDS_PREPAINT) {
                const HWND ctrl = draw.hdr.hwndFrom;
                const auto theme = UiTheme::result(prefs_.appearance, prefs_.surface_style);
                const bool primary = translation_visible_ ? ctrl == copy_translation_ : ctrl == copy_;
                const bool active = (ctrl == pin_.control() && pin_.pinned()) ||
                    (ctrl == merge_paragraphs_ && SendMessageW(ctrl, BM_GETCHECK, 0, 0) == BST_CHECKED) ||
                    (ctrl == translation_toggle_ && translation_visible_);
                UiGlyph glyph = UiGlyph::None;
                if (ctrl == pin_.control()) glyph = pin_.pinned() ? UiGlyph::PinFilled : UiGlyph::Pin;
                else if (ctrl == dark_appearance_) glyph = theme.dark ? UiGlyph::Sun : UiGlyph::Moon;
                else if (ctrl == review_settings_ || ctrl == translation_settings_) glyph = UiGlyph::Settings;
                else if (ctrl == recognize_) glyph = worker_.joinable() ? UiGlyph::Stop : UiGlyph::Refresh;
                else if (ctrl == translate_ && draw.rc.right - draw.rc.left <= dip(30, dpi_))
                    glyph = translation_worker_.joinable() ? UiGlyph::Stop : translation_ready() ? UiGlyph::Refresh : UiGlyph::Globe;
                else if (ctrl == pin_image_) glyph = UiGlyph::Pin;
                else if (ctrl == copy_ || ctrl == copy_translation_ || ctrl == copy_source_part_ || ctrl == copy_result_part_)
                    glyph = UiGlyph::Copy;
                else if (ctrl == close_ && reviewing_) glyph = UiGlyph::Close;
                else if (ctrl == swap_languages_) glyph = UiGlyph::Swap;
                else if (ctrl == read_source_ || ctrl == read_translation_) {
                    const bool playing = speaking_ == (ctrl == read_source_ ? SpeechPart::Source : SpeechPart::Translation);
                    glyph = playing ? UiGlyph::Stop : UiGlyph::VolumeOn;
                }
                const bool on_card = ctrl == recognize_ || ctrl == merge_paragraphs_ || ctrl == translate_ ||
                                     ctrl == swap_languages_ || ctrl == translation_settings_ ||
                                     ctrl == read_source_ || ctrl == read_translation_ ||
                                     ctrl == copy_source_part_ || ctrl == copy_result_part_;
                const auto bg = on_card ? theme.card_bg : theme.canvas_bg;
                if (glyph != UiGlyph::None && draw.rc.right - draw.rc.left <= dip(30, dpi_) &&
                    draw_tool_glyph_cd(draw, theme, dpi_, bg, glyph, active, ui_painter_)) return CDRF_SKIPDEFAULT;
                const auto compact_title = ctrl == merge_paragraphs_ && !prefs_.chinese() ? L"Merge" : nullptr;
                if (draw_themed_button_cd(draw, font_, theme, dpi_, bg, primary, active, glyph, &ui_painter_, false, compact_title))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == engine_) {
            if (HIWORD(wp) == CBN_DROPDOWN) refresh_engines();
            if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_SELENDCANCEL) engine_changed();
        }
        if (reinterpret_cast<HWND>(lp) == text_ && HIWORD(wp) == EN_CHANGE) {
            update_editor_scrollbar(text_);
            text_changed();
        }
        if (lp && (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_SELENDOK) &&
            (reinterpret_cast<HWND>(lp) == from_ || reinterpret_cast<HWND>(lp) == to_ || reinterpret_cast<HWND>(lp) == services_)) {
            const auto combo = reinterpret_cast<HWND>(lp);
            if (combo == services_ ? HIWORD(wp) != CBN_SELCHANGE : !accept_language_notification(combo, HIWORD(wp))) return 0;
            stop_speech();
            invalidate_translation();
            layout();
            if (reinterpret_cast<HWND>(lp) == to_ && !prefs_.remember_translation_target(language_choice(to_), std::wstring(language_style(to_))))
                status(L"已在本窗切换语种，无法保存到设置。", L"Language changed for this window. Couldn't save the preference.");
            else status(L"翻译选项已更改。", L"Translation options changed.");
            return 0;
        }
        if (lp && HIWORD(wp) == CBN_SELCHANGE && (LOWORD(wp) == Button::ResultService || LOWORD(wp) == Button::ComparisonService)) {
            select_translation_result(LOWORD(wp) == Button::ComparisonService);
            return 0;
        }
        if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp)) {
            case Button::Copy: copy_result(false); return 0;
            case Button::CopySourcePart: copy_result(true); return 0;
            case Button::CopyResultPart: copy_translation(true); return 0;
            case Button::CopyTable: copy_table(); return 0;
            case Button::Codes: show_codes(); return 0;
            case Button::PinImage: case Button::RecognizeFormula: {
                const auto control = reinterpret_cast<HWND>(lp);
                const auto action = LOWORD(wp) == Button::PinImage ? OcrImageAction::Pin : OcrImageAction::Formula;
                if (reviewing_ && !closing_ && control == (action == OcrImageAction::Pin ? pin_image_ : recognize_formula_)) {
                    if (!PostMessageW(host_, ocr_original_image_action, static_cast<WPARAM>(action), reinterpret_cast<LPARAM>(window_)))
                        status(L"无法打开原图。", L"Couldn't open the source image.");
                }
                return 0;
            }
            case Button::Review: request_review(); return 0;
            case Button::Recognize: recognize_again(); return 0;
            case Button::MergeParagraphs: toggle_text_flow(); return 0;
            case Button::TranslationPane: toggle_translation(); return 0;
            case Button::Translate: start_translation(); return 0;
            case Button::SwapLanguages: swap_translation_languages(); return 0;
            case Button::CopyTranslation: copy_translation(false); return 0;
            case Button::ReadSource: read_aloud(SpeechPart::Source); return 0;
            case Button::ReadTranslation: read_aloud(SpeechPart::Translation); return 0;
            case Button::TranslationSettings: PostMessageW(host_, translation_settings, 0, 0); return 0;
            case Button::ReviewSettings:
                if (reviewing_) PostMessageW(host_, needs_translation_settings() ? translation_settings : recognition_settings, 0, 0);
                return 0;
            case Button::DarkAppearance:
                if (reviewing_ && !high_contrast()) {
                    const auto next = dark_appearance(prefs_.appearance) ? Appearance::Light : Appearance::Dark;
                    if (!apply_appearance(host_, prefs_, next)) status(L"无法保存外观。", L"Couldn't save the appearance.");
                }
                return 0;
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
    if (self.panoramic_ && message == WM_GETDLGCODE)
        return wp == VK_NEXT || wp == VK_PRIOR ? DLGC_WANTMESSAGE : DLGC_WANTARROWS;
    if (message == WM_KEYDOWN) {
        if (wp == VK_NEXT || wp == VK_PRIOR) { self.pan_preview(wp == VK_NEXT ? 3 : -3); return 0; }
        if (wp == VK_DOWN || wp == VK_RIGHT) { self.pan_preview(1); return 0; }
        if (wp == VK_UP || wp == VK_LEFT) { self.pan_preview(-1); return 0; }
    }
    if (message == WM_SIZE || message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(window, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, preview_proc, id);
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK OcrWindow::text_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<OcrWindow*>(custom);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(window, text_proc, id);
    if ((window == self.translation_edit_ || window == self.comparison_edit_) && !self.translation_ready(window == self.comparison_edit_) &&
        (message == WM_COPY || (message == WM_KEYDOWN && wp == VK_INSERT && GetKeyState(VK_CONTROL) < 0))) return 0;
    const auto result = DefSubclassProc(window, message, wp, lp);
    // A multiline EDIT does not send EN_CHANGE for WM_SETTEXT. Treat a
    // successful replacement like typing, except while loading OCR data.
    if (message == WM_SETTEXT && result && window == self.text_ && self.mode_ == OcrMode::Text &&
        !self.setting_recognized_text_ && !self.closing_) self.text_changed();
    if (message == WM_SIZE || message == WM_SETTEXT || message == WM_SETFONT || message == EM_REPLACESEL)
        update_editor_scrollbar(window);
    if (window == self.text_ && (message == WM_KEYUP || message == WM_LBUTTONUP)) self.select_text_line();
    return result;
}

} // namespace wsnip::win
