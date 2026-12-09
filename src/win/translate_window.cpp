#include "win/translate_window.hpp"

#include "core/collage.hpp"
#include "win/messages.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Translate";
constexpr UINT worker_done = WM_APP + 53;
constexpr UINT new_text = WM_APP + 54;
constexpr UINT speech_event = WM_APP + 66;
constexpr int result_edit_limit = 100000;
enum Control { Paste = 1, Service, Translate, Copy, Close, SourceLanguage, TargetLanguage, ReadSource, ReadResult, ServicePicker };

std::wstring read_edit(HWND window, int limit = translation_text_limit) {
    const auto length = std::clamp(GetWindowTextLengthW(window), 0, limit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(static_cast<size_t>(GetWindowTextW(window, value.data(), length + 1)));
    return value;
}

void place(HWND window, int x, int y, int width, int height) {
    SetWindowPos(window, nullptr, x, y, std::max(1, width), std::max(1, height), SWP_NOACTIVATE | SWP_NOZORDER);
}

COLORREF rgb(D2D1_COLOR_F color) {
    return RGB(static_cast<int>(color.r * 255), static_cast<int>(color.g * 255), static_cast<int>(color.b * 255));
}
} // namespace

TranslateWindow::TranslateWindow(HWND host, const Preferences& prefs) : host_(host), prefs_(prefs) {}

TranslateWindow::~TranslateWindow() {
    speech_.stop();
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (panel_) DeleteObject(panel_);
    if (field_) DeleteObject(field_);
}

bool TranslateWindow::open(HWND foreground, Point anchor, Image image) {
    image_ = std::move(image);
    const bool screenshot = !image_.empty();
    panoramic_ = screenshot && (image_.height() >= 3LL * image_.width() || image_.width() >= 3LL * image_.height());
    if (screenshot && !graphics_.open()) return false;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW registration{};
    registration.hInstance = instance;
    registration.lpszClassName = window_class;
    registration.lpfnWndProc = dispatch;
    registration.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassW(&registration) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    dpi_ = monitor_dpi(anchor);
    const auto work = work_area(anchor);
    const int width = std::min(dip(865, dpi_), work.width());
    const int height = std::min(dip(screenshot ? 560 : 480, dpi_), work.height());
    const auto title = screenshot ? prefs_.label(L"WSnip 截图翻译", L"WSnip Screenshot Translation")
                                  : prefs_.label(L"WSnip 划词与文本翻译", L"WSnip Text Translation");
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        work.left + (work.width() - width) / 2, work.top + (work.height() - height) / 2,
        width, height, host_, nullptr, instance, this);
    if (!window_) return false;
    set_excluded_from_capture(window_);
    const auto child = [&](const wchar_t* type, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0) {
        return CreateWindowExW(extended, type, label, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    };
    constexpr auto edit = WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN;
    constexpr auto combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS;
    source_label_ = child(L"STATIC", prefs_.label(L"源语言", L"Source language"), SS_CENTERIMAGE | SS_ENDELLIPSIS);
    from_ = child(L"COMBOBOX", L"", combo, SourceLanguage);
    target_label_ = child(L"STATIC", prefs_.label(L"译文语言", L"Target language"), SS_CENTERIMAGE | SS_ENDELLIPSIS);
    to_ = child(L"COMBOBOX", L"", combo, TargetLanguage);
    service_label_ = child(L"STATIC", prefs_.label(L"翻译服务", L"Translation service"), SS_CENTERIMAGE);
    services_ = child(L"COMBOBOX", L"", combo, ServicePicker);
    if (screenshot) {
        const auto caption = panoramic_ ? prefs_.label(L"原图 · 滚轮或方向键查看", L"Source image · scroll or use arrows")
                                        : prefs_.label(L"原图", L"Source image");
        image_label_ = child(L"STATIC", caption, SS_CENTERIMAGE | SS_ENDELLIPSIS);
        preview_ = child(L"STATIC", prefs_.label(L"原图预览", L"Source image preview"), SS_NOTIFY | (panoramic_ ? WS_TABSTOP : 0));
        if (!image_label_ || !preview_ || !SetWindowSubclass(preview_, preview_proc, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
    }
    original_label_ = child(L"STATIC", prefs_.label(L"原文", L"Source text"), SS_CENTERIMAGE);
    source_ = child(L"EDIT", L"", edit, 0, WS_EX_CLIENTEDGE);
    read_source_ = child(L"BUTTON", prefs_.label(L"朗读原文", L"Read source"), WS_TABSTOP | WS_DISABLED, ReadSource);
    translated_label_ = child(L"STATIC", prefs_.label(L"译文", L"Translation"), SS_CENTERIMAGE);
    translated_ = child(L"EDIT", L"", edit | ES_READONLY, 0, WS_EX_CLIENTEDGE);
    read_result_ = child(L"BUTTON", prefs_.label(L"朗读译文", L"Read translation"), WS_TABSTOP | WS_DISABLED, ReadResult);
    status_ = child(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
    paste_ = child(L"BUTTON", prefs_.label(L"粘贴原文", L"Paste text"), WS_TABSTOP, Paste);
    settings_ = child(L"BUTTON", prefs_.label(L"服务设置", L"Service settings"), WS_TABSTOP, Service);
    translate_ = child(L"BUTTON", prefs_.label(L"翻译", L"Translate"), WS_TABSTOP, Translate);
    copy_ = child(L"BUTTON", prefs_.label(L"复制译文", L"Copy translation"), WS_TABSTOP, Copy);
    close_ = child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_TABSTOP, Close);
    if (!source_label_ || !from_ || !target_label_ || !to_ || !service_label_ || !services_ || !original_label_ || !source_ || !translated_label_ || !translated_ ||
        !read_source_ || !read_result_ || !status_ || !paste_ || !settings_ || !translate_ || !copy_ || !close_) return false;
    SendMessageW(source_, EM_SETLIMITTEXT, translation_text_limit, 0);
    SendMessageW(translated_, EM_SETLIMITTEXT, result_edit_limit, 0);
    SendMessageW(from_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"自动检测", L"Detect automatically")));
    for (const auto& language : translation_languages) {
        const auto name = reinterpret_cast<LPARAM>(prefs_.label(language.zh, language.en));
        SendMessageW(from_, CB_ADDSTRING, 0, name);
        SendMessageW(to_, CB_ADDSTRING, 0, name);
    }
    SendMessageW(from_, CB_SETCURSEL, 0, 0);
    SendMessageW(to_, CB_SETCURSEL, prefs_.chinese() ? 0 : 1, 0);
    appearance();
    reload_services();
    EnableWindow(copy_, FALSE);
    if (screenshot) {
        job_ = Job::Ocr;
        set_busy(true);
        status(L"正在离线识别原图…", L"Recognizing text on this device…");
        activate();
        worker_ = std::jthread([this, window = window_, language = prefs_.ocr_language](std::stop_token stop) {
            try {
                const std::wstring_view tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
                auto result = recognize_text(image_, stop, tag);
                selection_ = join_ocr_lines(result.lines);
                ocr_status_ = result.status;
            } catch (...) { ocr_status_ = OcrStatus::Failed; }
            PostMessageW(window, worker_done, 0, 0);
        });
    } else if (!foreground) {
        set_busy(false);
        status(L"输入或粘贴原文，再点击翻译。", L"Enter or paste source text, then choose Translate.");
        activate();
    } else {
        job_ = Job::Selection;
        worker_ = std::jthread([this, foreground, window = window_](std::stop_token stop) {
            try { if (!stop.stop_requested()) selection_ = selected_text(foreground); } catch (...) {}
            PostMessageW(window, worker_done, 0, 0);
        });
    }
    return true;
}

void TranslateWindow::activate() {
    if (closing_ || job_ == Job::Selection) return;
    if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
    else ShowWindow(window_, SW_SHOW);
    SetForegroundWindow(window_);
    SetFocus(job_ == Job::Ocr ? close_ : source_);
}

void TranslateWindow::reload_services() {
    if (closing_ || !services_) return;
    const auto& profiles = prefs_.translation_profiles;
    auto selected = profiles.primary;
    bool found = false;
    SendMessageW(services_, CB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < profiles.entries.size(); ++i) {
        const auto& entry = profiles.entries[i];
        if (chosen_service_ && IsEqualGUID(entry.connection.credential_scope, *chosen_service_)) {
            selected = i;
            found = true;
        }
        std::wstring title = entry.display_name(prefs_.chinese());
        if (i == profiles.primary) title += prefs_.label(L"（默认）", L" (default)");
        if (!entry.connection.enabled) title += prefs_.label(L"（已停用）", L" (disabled)");
        SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title.c_str()));
    }
    if (!found) chosen_service_.reset();
    SendMessageW(services_, CB_SETCURSEL, static_cast<WPARAM>(selected), 0);
    service_row_ = profiles.entries.size() > 1;
    if (!service_row_ && GetFocus() == services_) SetFocus(source_);
    ShowWindow(service_label_, service_row_ ? SW_SHOWNA : SW_HIDE);
    ShowWindow(services_, service_row_ ? SW_SHOWNA : SW_HIDE);
    layout();
}

void TranslateWindow::layout() {
    if (!close_) return;
    RECT area{};
    GetClientRect(window_, &area);
    const int w = area.right, h = area.bottom;
    const auto unit = [&](int n) { return dip(n, dpi_); };
    const int edge = unit(14), gap = unit(12), height = unit(29);
    const int column = std::max(1, (w - edge * 2 - gap) / 2);
    const int second = edge + column + gap;
    const int language_label = unit(116);
    place(source_label_, edge, edge, language_label - unit(4), height);
    place(from_, edge + language_label, edge, column - language_label, unit(252));
    place(target_label_, second, edge, language_label - unit(4), height);
    place(to_, second + language_label, edge, column - language_label, unit(252));
    const int next_row = edge + height + gap;
    if (service_row_) {
        const int service_label_width = unit(136);
        place(service_label_, edge, next_row, service_label_width - unit(4), height);
        place(services_, edge + service_label_width, next_row, w - edge * 2 - service_label_width, unit(238));
    }
    const int panel_top = next_row + (service_row_ ? height + unit(5) : 0), input_top = panel_top + unit(26);
    const int footer = h - edge - height, status_top = footer - height - unit(5);
    const int content_bottom = status_top - unit(4);
    const int speech_width = std::min(unit(178), column * 2 / 3);
    const auto text_header = [&](HWND label, HWND button, int x, int y) {
        place(label, x, y, column - speech_width - unit(6), unit(26));
        place(button, x + column - speech_width, y, speech_width, unit(24));
    };
    if (preview_) {
        const int split = input_top + std::max(1, (content_bottom - input_top) * 2 / 5);
        place(image_label_, edge, panel_top, column, unit(26));
        place(preview_, edge, input_top, column, content_bottom - input_top);
        text_header(original_label_, read_source_, second, panel_top);
        place(source_, second, input_top, column, split - input_top);
        text_header(translated_label_, read_result_, second, split + unit(6));
        const int result_top = split + unit(32);
        place(translated_, second, result_top, column, content_bottom - result_top);
    } else {
        text_header(original_label_, read_source_, edge, panel_top);
        text_header(translated_label_, read_result_, second, panel_top);
        place(source_, edge, input_top, column, content_bottom - input_top);
        place(translated_, second, input_top, column, content_bottom - input_top);
    }
    place(status_, edge, status_top, w - edge * 2, height);
    const int space = unit(6);
    const int button = std::clamp((w - 2 * edge - 4 * space) / 5, 1, unit(128));
    place(paste_, edge, footer, button, height);
    place(settings_, edge + button + space, footer, button, height);
    int right = w - edge;
    for (const auto control : {close_, copy_, translate_}) {
        place(control, right - button, footer, button, height);
        right -= button + space;
    }
}

void TranslateWindow::appearance() {
    if (!close_) return;
    const auto palette = Palette::load(prefs_.appearance);
    const bool contrast = high_contrast();
    const BOOL dark = !contrast && (prefs_.appearance == Appearance::Dark ||
        (prefs_.appearance == Appearance::System && system_dark()));
    ink_ = rgb(palette.ink);
    panel_color_ = rgb(palette.panel);
    field_color_ = contrast ? GetSysColor(COLOR_WINDOW) : dark ? RGB(27, 32, 42) : RGB(255, 255, 255);
    if (panel_) DeleteObject(panel_);
    if (field_) DeleteObject(field_);
    panel_ = CreateSolidBrush(panel_color_);
    field_ = CreateSolidBrush(field_color_);
    DwmSetWindowAttribute(window_, 20, &dark, sizeof(dark));
    const auto font = CreateFontW(-dip(14, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    for (auto control : {source_label_, target_label_, original_label_, translated_label_, from_, to_, service_label_, services_, source_, translated_,
                         read_source_, read_result_, status_, paste_, settings_, translate_, copy_, close_, image_label_})
        if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (font_) DeleteObject(font_);
    font_ = font;
    InvalidateRect(window_, nullptr, TRUE);
    if (preview_) InvalidateRect(preview_, nullptr, FALSE);
}

void TranslateWindow::set_busy(bool running) {
    for (auto control : {from_, to_, services_, paste_, settings_}) EnableWindow(control, !running);
    SendMessageW(source_, EM_SETREADONLY, running, 0);
    const bool stop_button = running && job_ != Job::Ocr;
    SetWindowTextW(translate_, stop_button ? prefs_.label(L"停止翻译", L"Stop") : prefs_.label(L"翻译", L"Translate"));
    EnableWindow(translate_, job_ != Job::Ocr);
    update_source_speech();
}

void TranslateWindow::invalidate_result() {
    if (speaking_ == SpeechPart::Result) stop_speech();
    translated_ready_ = false;
    EnableWindow(copy_, FALSE);
    EnableWindow(read_result_, FALSE);
    SetWindowTextW(translated_, L"");
    output_.clear();
    previous_cr_ = false;
}

void TranslateWindow::start() {
    if (job_ == Job::Selection || job_ == Job::Ocr || closing_) return;
    if (job_ == Job::Translation) { worker_.request_stop(); return; }
    if (GetWindowTextLengthW(source_) > translation_text_limit) {
        status(L"原文超过 12,000 字符，请分段翻译。", L"Source exceeds 12,000 characters. Translate a shorter passage.");
        return;
    }
    auto text = read_edit(source_);
    if (text.find_first_not_of(L" \r\n\t") == text.npos) { status(L"请先输入原文。", L"Enter source text first."); return; }
    const auto& profiles = prefs_.translation_profiles;
    const auto chosen = std::ranges::find_if(profiles.entries, [&](const auto& entry) {
        return chosen_service_ && IsEqualGUID(entry.connection.credential_scope, *chosen_service_);
    });
    const auto profile = (chosen != profiles.entries.end() ? *chosen : profiles.default_service()).connection;
    if (!profile.enabled || !valid_translation_profile(profile)) {
        status(L"请在服务设置中启用翻译并保存接口。", L"Enable and configure translation in Service settings.");
        return;
    }
    const auto current = [](HWND control) { return SendMessageW(control, CB_GETCURSEL, 0, 0); };
    const auto from = current(from_), to = current(to_);
    const auto count = static_cast<LRESULT>(std::size(translation_languages));
    if (from < 0 || from > count || to < 0 || to >= count) return;
    const auto source_language = from == 0 ? L"" : translation_languages[from - 1].en;
    const auto target_language = translation_languages[to].en;
    invalidate_result();
    set_busy(true);
    job_ = Job::Translation;
    status(L"正在翻译…", L"Translating…");
    worker_ = std::jthread([this, window = window_, profile, text = std::move(text), source_language, target_language](std::stop_token stop) {
        try {
            result_ = translate_text(profile, text, source_language, target_language, stop,
                                     [this](std::wstring_view piece) { receive_chunk(piece); });
        } catch (...) { result_ = {}; }
        PostMessageW(window, worker_done, 0, 0);
    });
}

void TranslateWindow::copy() {
    if (!translated_ready_) return;
    if (copy_text(window_, output_)) status(L"已复制译文", L"Translation copied");
    else status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
}

void TranslateWindow::update_source_speech() {
    EnableWindow(read_source_, job_ != Job::Selection && job_ != Job::Ocr && GetWindowTextLengthW(source_) > 0);
}

void TranslateWindow::set_speaking(SpeechPart part) {
    if (speaking_ == part) return;
    speaking_ = part;
    SetWindowTextW(read_source_, part == SpeechPart::Source ? prefs_.label(L"停止朗读原文", L"Stop reading source")
                                                            : prefs_.label(L"朗读原文", L"Read source"));
    SetWindowTextW(read_result_, part == SpeechPart::Result ? prefs_.label(L"停止朗读译文", L"Stop reading translation")
                                                            : prefs_.label(L"朗读译文", L"Read translation"));
}

void TranslateWindow::stop_speech() {
    speech_.stop();
    set_speaking(SpeechPart::None);
}

void TranslateWindow::read_aloud(SpeechPart part) {
    const bool source = part == SpeechPart::Source;
    if (closing_ || !IsWindowEnabled(source ? read_source_ : read_result_)) return;
    if (speaking_ == part) { stop_speech(); return; }
    stop_speech();
    const auto index = SendMessageW(source ? from_ : to_, CB_GETCURSEL, 0, 0) - (source ? 1 : 0);
    const auto* language = index >= 0 && index < static_cast<LRESULT>(std::size(translation_languages))
        ? translation_languages[index].tag : nullptr;
    const auto text = source ? read_edit(source_) : read_edit(translated_, result_edit_limit);
    switch (speech_.start(window_, speech_event, text, language)) {
    case SpeechStart::Started: set_speaking(part); break;
    case SpeechStart::Empty: status(L"请先输入原文。", L"Enter source text first."); break;
    case SpeechStart::NoVoice:
        status(L"找不到当前语言的 Windows 桌面语音。", L"No Windows desktop voice is installed for this language."); break;
    case SpeechStart::Failed:
        status(L"无法开始朗读。", L"Couldn't start reading aloud."); break;
    }
}

void TranslateWindow::receive_chunk(std::wstring_view piece) {
    std::scoped_lock lock(chunks_mutex_);
    const bool notify = pending_.empty();
    pending_.append(piece);
    if (notify) PostMessageW(window_, new_text, 0, 0);
}

void TranslateWindow::drain() {
    std::wstring chunk;
    {
        std::scoped_lock lock(chunks_mutex_);
        chunk.swap(pending_);
    }
    if (chunk.empty() || closing_ || job_ != Job::Translation) return;
    std::wstring normalized;
    normalized.reserve(chunk.size());
    for (const auto ch : chunk) {
        if (ch == L'\n' && !previous_cr_) normalized += L'\r';
        normalized += ch;
        previous_cr_ = ch == L'\r';
    }
    SendMessageW(translated_, EM_SETSEL, output_.size(), output_.size());
    SendMessageW(translated_, EM_SETREADONLY, FALSE, 0);
    SendMessageW(translated_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(normalized.c_str()));
    SendMessageW(translated_, EM_SETREADONLY, TRUE, 0);
    output_ += normalized;
}

void TranslateWindow::finished() {
    if (!worker_.joinable()) return;
    const bool stopped = worker_.get_stop_token().stop_requested();
    worker_.join();
    if (closing_) { PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_)); return; }
    if (job_ == Job::Ocr) {
        const bool empty = selection_.empty();
        const bool over_limit = selection_.size() > translation_text_limit;
        const bool focus_source = GetFocus() == close_;
        SetWindowTextW(source_, selection_.c_str());
        std::wstring{}.swap(selection_);
        job_ = Job::Idle;
        set_busy(false);
        if (focus_source) SetFocus(source_);
        if (ocr_status_ == OcrStatus::Unavailable)
            status(L"识字语言不可用，可输入原文。", L"OCR language unavailable. You can enter the source text.");
        else if (ocr_status_ != OcrStatus::Complete)
            status(L"未能识字，可输入原文。", L"Couldn't recognize text. You can enter the source text.");
        else if (empty)
            status(L"未找到文字，可输入原文。", L"No text found. You can enter the source text.");
        else if (over_limit)
            status(L"原文超过 12,000 字符，请分段翻译。", L"Source exceeds 12,000 characters. Translate a shorter passage.");
        else status(L"已离线识字，核对原文后点击翻译。", L"OCR complete. Review the source text and choose Translate to send it.");
        return;
    }
    if (job_ == Job::Selection) {
        job_ = Job::Idle;
        const auto hint = selection_.empty();
        SetWindowTextW(source_, selection_.c_str());
        update_source_speech();
        selection_.clear();
        selection_.shrink_to_fit();
        if (hint) status(L"未取得选区，可输入或粘贴原文。", L"No selection available. Enter or paste source text.");
        else status(L"已读取选区。点击翻译发送原文。", L"Selection loaded. Choose Translate to send it.");
        activate();
        return;
    }
    drain();
    job_ = Job::Idle;
    set_busy(false);
    const auto complete = stopped ? TranslateStatus::Canceled : result_.status;
    translated_ready_ = complete == TranslateStatus::Complete && output_.find_first_not_of(L" \t\r\n") != output_.npos;
    EnableWindow(copy_, translated_ready_);
    EnableWindow(read_result_, translated_ready_);
    if (translated_ready_) { status(L"翻译完成", L"Translation complete"); return; }
    switch (complete) {
    case TranslateStatus::Canceled: status(L"翻译已停止", L"Translation stopped"); break;
    case TranslateStatus::InvalidProfile: case TranslateStatus::Disabled:
        status(L"请检查翻译服务设置。", L"Check the translation service settings."); break;
    case TranslateStatus::HttpError: {
        const auto caption = std::wstring(prefs_.label(L"服务返回 HTTP ", L"Service returned HTTP ")) + std::to_wstring(result_.http_status);
        SetWindowTextW(status_, caption.c_str());
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
        break;
    }
    case TranslateStatus::Limit: status(L"译文超出限制，请分段翻译。", L"Translation exceeded the size limit. Try a shorter passage."); break;
    case TranslateStatus::InvalidResponse: case TranslateStatus::Complete:
        status(L"未收到完整译文。", L"The service did not return a complete translation."); break;
    case TranslateStatus::Network: status(L"无法连接翻译服务。", L"Couldn't reach the translation service."); break;
    }
}

void TranslateWindow::status(const wchar_t* zh, const wchar_t* en) {
    SetWindowTextW(status_, prefs_.label(zh, en));
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_, OBJID_CLIENT, CHILDID_SELF);
}

void TranslateWindow::close() {
    if (closing_) return;
    closing_ = true;
    stop_speech();
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool TranslateWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (preview_ && panoramic_ && message.message == WM_MOUSEWHEEL && WindowFromPoint(message.pt) == preview_) {
        wheel_remainder_ += GET_WHEEL_DELTA_WPARAM(message.wParam);
        pan_preview(-(wheel_remainder_ / WHEEL_DELTA));
        wheel_remainder_ %= WHEEL_DELTA;
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {from_, to_, services_}) if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
            SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
            return true;
        }
        close();
        return true;
    }
    if (message.message == WM_KEYDOWN && message.wParam == VK_RETURN && GetKeyState(VK_CONTROL) < 0) { start(); return true; }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT TranslateWindow::message(UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: {
        RECT bounds{};
        GetWindowRect(window_, &bounds);
        const auto area = work_area(handle_point(rect(bounds), Handle::None));
        const int minimum_height = (preview_ ? 340 : 300) + (service_row_ ? 34 : 0);
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(area.width(), dip(645, dpi_)), std::min(area.height(), dip(minimum_height, dpi_))};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto bounds = rect(*reinterpret_cast<const RECT*>(lp));
        place(window_, bounds.left, bounds.top, bounds.width(), bounds.height());
        appearance();
        layout();
        return 0;
    }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: appearance(); return 0;
    case WM_ERASEBKGND: {
        RECT rect{};
        GetClientRect(window_, &rect);
        FillRect(reinterpret_cast<HDC>(wp), &rect, panel_ ? panel_ : GetSysColorBrush(COLOR_WINDOW));
        return 1;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        if (!panel_ || !field_) break;
        const auto control = reinterpret_cast<HWND>(lp);
        const auto dc = reinterpret_cast<HDC>(wp);
        const bool result = control == source_ || control == translated_;
        SetTextColor(dc, ink_);
        SetBkColor(dc, result ? field_color_ : panel_color_);
        return reinterpret_cast<LRESULT>(result ? field_ : panel_);
    }
    case WM_COMMAND: {
        const auto id = LOWORD(wp), event = HIWORD(wp);
        if (event == EN_CHANGE && reinterpret_cast<HWND>(lp) == source_ && job_ == Job::Idle) {
            if (speaking_ == SpeechPart::Source) stop_speech();
            invalidate_result();
            update_source_speech();
        }
        if (event == CBN_SELCHANGE && (id == SourceLanguage || id == TargetLanguage) && job_ == Job::Idle) {
            if (id == SourceLanguage && speaking_ == SpeechPart::Source) stop_speech();
            invalidate_result();
        }
        if (event == CBN_SELCHANGE && id == ServicePicker && job_ == Job::Idle) {
            const auto chosen = SendMessageW(services_, CB_GETCURSEL, 0, 0);
            const auto& entries = prefs_.translation_profiles.entries;
            if (chosen >= 0 && static_cast<size_t>(chosen) < entries.size()) {
                chosen_service_ = entries[static_cast<size_t>(chosen)].connection.credential_scope;
                invalidate_result();
            }
            return 0;
        }
        if (event != BN_CLICKED || !lp) break;
        switch (id) {
        case Paste: {
            auto text = clipboard_text(window_);
            if (text.size() > translation_text_limit) status(L"原文太长，请分段粘贴。", L"Source text is too long. Paste a shorter passage.");
            else if (text.empty()) status(L"剪贴板没有文本。", L"There is no text on the clipboard.");
            else {
                stop_speech();
                SetWindowTextW(source_, text.c_str());
                invalidate_result();
                update_source_speech();
                SetFocus(source_);
            }
            return 0;
        }
        case Service: PostMessageW(host_, translation_settings, 0, 0); return 0;
        case Translate: start(); return 0;
        case Copy: copy(); return 0;
        case ReadSource: read_aloud(SpeechPart::Source); return 0;
        case ReadResult: read_aloud(SpeechPart::Result); return 0;
        case Close: close(); return 0;
        }
        break;
    }
    case new_text: drain(); return 0;
    case worker_done: finished(); return 0;
    case speech_event: {
        const auto result = speech_.receive_events();
        if (result != SpeechEnd::Pending) set_speaking(SpeechPart::None);
        if (result == SpeechEnd::Failed) status(L"朗读失败。", L"Couldn't read the text aloud.");
        return 0;
    }
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(window_, message, wp, lp);
}

void TranslateWindow::paint_preview() {
    if (!preview_surface_.open(graphics_, preview_, preview_proxy_, false)) return;
    RECT client{};
    GetClientRect(preview_, &client);
    const auto viewport = rect(client).inflated(-dip(4, dpi_));
    visible_ = ocr_preview_region({image_.width(), image_.height()}, {viewport.width(), viewport.height()}, preview_center_);
    const auto drawn = aspect_fit_rect(viewport, {visible_.width(), visible_.height()});
    if (drawn.empty()) return;
    const auto proxy = aspect_fit_rect({0, 0, std::min({1440, drawn.width(), visible_.width()}),
                                             std::min({1080, drawn.height(), visible_.height()})},
                                       {visible_.width(), visible_.height()});
    if (sampled_ != visible_ || proxy.width() != preview_proxy_.width() || proxy.height() != preview_proxy_.height()) {
        preview_proxy_ = sample_collage_image(image_, visible_, {proxy.width(), proxy.height()});
        sampled_ = visible_;
        preview_surface_.bitmap.Reset();
    }
    const auto palette = Palette::load(prefs_.appearance);
    auto& target = *preview_surface_.target.Get();
    if (!preview_surface_.bitmap && !preview_proxy_.empty()) preview_surface_.bitmap = make_bitmap(target, preview_proxy_);
    Painter pen(target, graphics_);
    target.BeginDraw();
    target.Clear(palette.panel);
    if (preview_surface_.bitmap) target.DrawBitmap(preview_surface_.bitmap.Get(), box(drawn));
    pen.border(rect(client).inflated(-1), GetFocus() == preview_ ? palette.blue : palette.edge, GetFocus() == preview_ ? 2 : 1);
    if (FAILED(target.EndDraw())) preview_surface_.reset();
}

void TranslateWindow::pan_preview(int steps) {
    if (visible_.empty() || steps == 0) return;
    const bool vertical = image_.height() >= 3LL * image_.width();
    const int length = vertical ? image_.height() : image_.width();
    const int page = vertical ? visible_.height() : visible_.width();
    auto center = handle_point(visible_, Handle::None);
    auto& value = vertical ? center.y : center.x;
    value = static_cast<int>(std::clamp<int64_t>(value + int64_t{steps} * std::max(1, page / 3), 0, length));
    preview_center_ = center;
    InvalidateRect(preview_, nullptr, FALSE);
}

LRESULT CALLBACK TranslateWindow::preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR custom) {
    auto& self = *reinterpret_cast<TranslateWindow*>(custom);
    switch (message) {
    case WM_GETDLGCODE: if (self.panoramic_) return DLGC_WANTARROWS; break;
    case WM_KEYDOWN:
        if (!self.panoramic_) break;
        if (wp == VK_LEFT || wp == VK_UP || wp == VK_PRIOR) { self.pan_preview(wp == VK_PRIOR ? -3 : -1); return 0; }
        if (wp == VK_RIGHT || wp == VK_DOWN || wp == VK_NEXT) { self.pan_preview(wp == VK_NEXT ? 3 : 1); return 0; }
        break;
    case WM_LBUTTONDOWN: if (self.panoramic_) SetFocus(window); return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_SIZE: InvalidateRect(window, nullptr, FALSE); break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        try { self.paint_preview(); } catch (...) { self.preview_surface_.reset(); }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_NCDESTROY: RemoveWindowSubclass(window, preview_proc, id); break;
    }
    return DefSubclassProc(window, message, wp, lp);
}

LRESULT CALLBACK TranslateWindow::dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
        auto* self = static_cast<TranslateWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<TranslateWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_NCDESTROY) {
        self->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, message, wp, lp);
    }
    try { return self->message(message, wp, lp); }
    catch (...) { self->close(); return 0; }
}

} // namespace wsnip::win
