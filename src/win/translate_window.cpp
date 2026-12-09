#include "win/translate_window.hpp"

#include "win/messages.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <dwmapi.h>
#include <oleacc.h>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Translate";
constexpr UINT worker_done = WM_APP + 53;
constexpr UINT new_text = WM_APP + 54;
enum Control { Paste = 1, Service, Translate, Copy, Close, SourceLanguage, TargetLanguage };

std::wstring read_edit(HWND window) {
    const auto length = std::clamp(GetWindowTextLengthW(window), 0, translation_text_limit);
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
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (panel_) DeleteObject(panel_);
    if (field_) DeleteObject(field_);
}

bool TranslateWindow::open(HWND foreground, Point anchor) {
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
    const int height = std::min(dip(480, dpi_), work.height());
    const auto title = prefs_.label(L"WSnip 划词与文本翻译", L"WSnip Text Translation");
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
    original_label_ = child(L"STATIC", prefs_.label(L"原文", L"Source text"), SS_CENTERIMAGE);
    source_ = child(L"EDIT", L"", edit, 0, WS_EX_CLIENTEDGE);
    translated_label_ = child(L"STATIC", prefs_.label(L"译文", L"Translation"), SS_CENTERIMAGE);
    translated_ = child(L"EDIT", L"", edit | ES_READONLY, 0, WS_EX_CLIENTEDGE);
    status_ = child(L"STATIC", L"", SS_CENTERIMAGE | SS_ENDELLIPSIS);
    paste_ = child(L"BUTTON", prefs_.label(L"粘贴原文", L"Paste text"), WS_TABSTOP, Paste);
    settings_ = child(L"BUTTON", prefs_.label(L"服务设置", L"Service settings"), WS_TABSTOP, Service);
    translate_ = child(L"BUTTON", prefs_.label(L"翻译", L"Translate"), WS_TABSTOP, Translate);
    copy_ = child(L"BUTTON", prefs_.label(L"复制译文", L"Copy translation"), WS_TABSTOP, Copy);
    close_ = child(L"BUTTON", prefs_.label(L"关闭", L"Close"), WS_TABSTOP, Close);
    if (!source_label_ || !from_ || !target_label_ || !to_ || !original_label_ || !source_ || !translated_label_ || !translated_ ||
        !status_ || !paste_ || !settings_ || !translate_ || !copy_ || !close_) return false;
    SendMessageW(source_, EM_SETLIMITTEXT, translation_text_limit, 0);
    SendMessageW(translated_, EM_SETLIMITTEXT, 100000, 0);
    SendMessageW(from_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"自动检测", L"Detect automatically")));
    for (const auto& language : translation_languages) {
        const auto name = reinterpret_cast<LPARAM>(prefs_.label(language.zh, language.en));
        SendMessageW(from_, CB_ADDSTRING, 0, name);
        SendMessageW(to_, CB_ADDSTRING, 0, name);
    }
    SendMessageW(from_, CB_SETCURSEL, 0, 0);
    SendMessageW(to_, CB_SETCURSEL, prefs_.chinese() ? 0 : 1, 0);
    appearance();
    layout();
    EnableWindow(copy_, FALSE);
    if (!foreground) {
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
    SetFocus(source_);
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
    const int panel_top = edge + height + gap, input_top = panel_top + unit(26);
    const int footer = h - edge - height, status_top = footer - height - unit(5);
    place(original_label_, edge, panel_top, column, unit(26));
    place(translated_label_, second, panel_top, column, unit(26));
    place(source_, edge, input_top, column, status_top - input_top - unit(4));
    place(translated_, second, input_top, column, status_top - input_top - unit(4));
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
    for (auto control : {source_label_, target_label_, original_label_, translated_label_, from_, to_, source_, translated_,
                         status_, paste_, settings_, translate_, copy_, close_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    if (font_) DeleteObject(font_);
    font_ = font;
    InvalidateRect(window_, nullptr, TRUE);
}

void TranslateWindow::set_busy(bool running) {
    for (auto control : {from_, to_, paste_, settings_}) EnableWindow(control, !running);
    SendMessageW(source_, EM_SETREADONLY, running, 0);
    SetWindowTextW(translate_, running ? prefs_.label(L"停止翻译", L"Stop") : prefs_.label(L"翻译", L"Translate"));
    EnableWindow(translate_, TRUE);
}

void TranslateWindow::invalidate_result() {
    translated_ready_ = false;
    EnableWindow(copy_, FALSE);
    SetWindowTextW(translated_, L"");
    output_.clear();
    previous_cr_ = false;
}

void TranslateWindow::start() {
    if (job_ == Job::Selection || closing_) return;
    if (job_ == Job::Translation) { worker_.request_stop(); return; }
    auto text = read_edit(source_);
    if (text.find_first_not_of(L" \r\n\t") == text.npos) { status(L"请先输入原文。", L"Enter source text first."); return; }
    const auto profile = prefs_.translation;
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
    if (job_ == Job::Selection) {
        job_ = Job::Idle;
        const auto hint = selection_.empty();
        SetWindowTextW(source_, selection_.c_str());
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
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(window_));
}

bool TranslateWindow::route(MSG& message) {
    if (closing_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        for (const auto combo : {from_, to_}) if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) {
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
        reinterpret_cast<MINMAXINFO*>(lp)->ptMinTrackSize = {std::min(area.width(), dip(645, dpi_)), std::min(area.height(), dip(300, dpi_))};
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
        if (event == EN_CHANGE && reinterpret_cast<HWND>(lp) == source_ && job_ == Job::Idle) invalidate_result();
        if (event == CBN_SELCHANGE && (id == SourceLanguage || id == TargetLanguage) && job_ == Job::Idle) invalidate_result();
        if (event != BN_CLICKED || !lp) break;
        switch (id) {
        case Paste: {
            auto text = clipboard_text(window_);
            if (text.size() > translation_text_limit) status(L"原文太长，请分段粘贴。", L"Source text is too long. Paste a shorter passage.");
            else if (text.empty()) status(L"剪贴板没有文本。", L"There is no text on the clipboard.");
            else { SetWindowTextW(source_, text.c_str()); invalidate_result(); SetFocus(source_); }
            return 0;
        }
        case Service: PostMessageW(host_, translation_settings, 0, 0); return 0;
        case Translate: start(); return 0;
        case Copy: copy(); return 0;
        case Close: close(); return 0;
        }
        break;
    }
    case new_text: drain(); return 0;
    case worker_done: finished(); return 0;
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(window_, message, wp, lp);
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
