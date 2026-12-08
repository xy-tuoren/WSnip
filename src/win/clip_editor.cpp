#include "win/clip_editor.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <windowsx.h>
#include <cstdlib>
#include <cwchar>
#include <tuple>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto editor_class = L"WSnip.ClipEditor";
constexpr auto viewport_class = L"WSnip.ClipViewport";
constexpr UINT_PTR playback_timer = 1;
constexpr int slider_steps = 10000;
constexpr UINT export_done = WM_APP + 38;
constexpr int button_base = 700;

COLORREF rgb(D2D1_COLOR_F value) {
    return RGB(static_cast<int>(255 * value.r + 0.5f), static_cast<int>(255 * value.g + 0.5f), static_cast<int>(255 * value.b + 0.5f));
}

Rect fit(Rect viewport, Point image) {
    if (image.x <= 0 || image.y <= 0 || viewport.empty()) return {};
    const auto scale = std::min(static_cast<double>(viewport.width()) / image.x, static_cast<double>(viewport.height()) / image.y);
    const int w = static_cast<int>(image.x * scale), h = static_cast<int>(image.y * scale);
    const auto center = handle_point(viewport, Handle::None);
    return {center.x - w / 2, center.y - h / 2, center.x - w / 2 + w, center.y - h / 2 + h};
}

std::wstring time_label(int64_t time) {
    wchar_t text[40]{};
    const auto tenths = time / (media_second / 10);
    swprintf_s(text, L"%02lld:%02lld.%lld", static_cast<long long>(tenths / 600),
               static_cast<long long>((tenths / 10) % 60), static_cast<long long>(tenths % 10));
    return text;
}
} // namespace

ClipEditor::ClipEditor(HWND host, std::filesystem::path source, RecordingFormat format, const Preferences& prefs)
    : host_(host), source_(std::move(source)), format_(format), prefs_(prefs), palette_(Palette::load(prefs.appearance)) {}

ClipEditor::~ClipEditor() {
    preview_worker_.stop();
    if (exporter_.joinable()) { exporter_.request_stop(); exporter_.join(); }
    playback_.reset();
    if (window_) DestroyWindow(window_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (owns_source_) DeleteFileW(source_.c_str());
}

bool ClipEditor::open() {
    if (!graphics_.open()) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = editor_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    cls.lpszClassName = viewport_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES};
    if (!InitCommonControlsEx(&common)) return false;
    const auto cursor = screen_cursor();
    dpi_ = monitor_dpi(cursor);
    const auto work = work_area(cursor);
    const int w = std::min(work.width(), dip(740, dpi_)), h = std::min(work.height(), dip(540, dpi_));
    const auto center = handle_point(work, Handle::None);
    const auto caption = format_ == RecordingFormat::Gif ? prefs_.label(L"裁剪录屏 GIF", L"Trim GIF recording")
                                                        : prefs_.label(L"裁剪录屏 MP4", L"Trim MP4 recording");
    window_ = CreateWindowExW(0, editor_class, caption, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        center.x - w / 2, center.y - h / 2, w, h, nullptr, nullptr, cls.hInstance, this);
    if (!window_) return false;
    background_ = CreateSolidBrush(rgb(palette_.panel));
    viewport_ = CreateWindowExW(0, viewport_class, L"", WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, window_, nullptr, cls.hInstance, this);
    if (!background_ || !viewport_ || !controls()) return false;
    font_ = CreateFontW(-dip(13, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (font_) for (const auto control : controls_) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    layout();
    update();
    if (format_ == RecordingFormat::Mp4) {
        playback_.emplace();
        if (!playback_->open(window_, viewport_, source_)) { playback_.reset(); preview_error_ = true; }
    }
    preview_worker_.start(window_, source_, format_);
    ShowWindow(window_, SW_SHOWNORMAL);
    focus();
    return true;
}

void ClipEditor::focus() const {
    if (!window_ || closing_) return;
    if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
    SetForegroundWindow(window_);
}

bool ClipEditor::controls() {
    const auto make = [&](Control index, const wchar_t* kind, const wchar_t* caption, DWORD style) {
        controls_[index] = CreateWindowExW(0, kind, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_base + index)), GetModuleHandleW(nullptr), nullptr);
        return controls_[index] != nullptr;
    };
    const auto slider = [&](Control id, Control label, const wchar_t* caption) {
        if (!make(label, L"STATIC", caption, SS_CENTERIMAGE | SS_NOPREFIX) ||
            !make(id, TRACKBAR_CLASSW, caption, WS_TABSTOP | TBS_NOTICKS | TBS_TRANSPARENTBKGND)) return false;
        SendMessageW(controls_[id], TBM_SETRANGE, FALSE, MAKELPARAM(0, slider_steps));
        SendMessageW(controls_[id], TBM_SETLINESIZE, 0, 20);
        SendMessageW(controls_[id], TBM_SETPAGESIZE, 0, 500);
        return true;
    };
    if (!slider(Start, StartLabel, prefs_.label(L"开始", L"Start")) ||
        !slider(End, EndLabel, prefs_.label(L"结束", L"End")) ||
        !slider(Seek, SeekLabel, prefs_.label(L"播放位置", L"Playhead"))) return false;
    for (auto [id, zh, en] : {std::tuple{Play, L"播放", L"Play"}, {Mute, L"静音预览", L"Mute preview"},
            {Reset, L"还原", L"Reset"}, {Save, L"保存…", L"Save…"}, {Close, L"关闭", L"Close"}}) {
        const DWORD style = id == Mute ? BS_AUTOCHECKBOX | BS_PUSHLIKE : BS_PUSHBUTTON;
        if (!make(id, L"BUTTON", prefs_.label(zh, en), WS_TABSTOP | style)) return false;
    }
    return make(Status, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS);
}

void ClipEditor::layout() {
    if (!viewport_ || !controls_[Status]) return;
    const auto s = [this](int units) { return dip(units, dpi_); };
    RECT client{};
    GetClientRect(window_, &client);
    const int width = client.right, height = client.bottom;
    const int edge = s(14), footer = height - s(41);
    timeline_ = {edge, footer - s(103), width - edge, footer - s(68)};
    const auto place = [](HWND control, Rect r) {
        SetWindowPos(control, nullptr, r.left, r.top, std::max(1, r.width()), std::max(1, r.height()), SWP_NOACTIVATE | SWP_NOZORDER);
    };
    place(viewport_, {edge, edge, width - edge, timeline_.top - s(12)});
    const int divider = width / 2;
    place(controls_[StartLabel], {edge, timeline_.bottom + s(2), edge + s(48), timeline_.bottom + s(24)});
    place(controls_[Start], {edge + s(52), timeline_.bottom + s(1), divider - s(10), timeline_.bottom + s(25)});
    place(controls_[EndLabel], {divider, timeline_.bottom + s(2), divider + s(48), timeline_.bottom + s(24)});
    place(controls_[End], {divider + s(52), timeline_.bottom + s(1), width - edge, timeline_.bottom + s(25)});
    place(controls_[SeekLabel], {edge, timeline_.bottom + s(26), edge + s(66), timeline_.bottom + s(46)});
    place(controls_[Seek], {edge + s(68), timeline_.bottom + s(24), width - edge, timeline_.bottom + s(49)});
    place(controls_[Status], {edge, footer - s(19), width - edge, footer});
    place(controls_[Play], {edge, footer, edge + s(72), footer + s(29)});
    place(controls_[Mute], {edge + s(78), footer, edge + s(181), footer + s(29)});
    place(controls_[Reset], {edge + s(187), footer, edge + s(251), footer + s(29)});
    place(controls_[Save], {width - edge - s(166), footer, width - edge - s(80), footer + s(29)});
    place(controls_[Close], {width - edge - s(74), footer, width - edge, footer + s(29)});
    if (playback_ && previews_.info) {
        RECT view{};
        GetClientRect(viewport_, &view);
        playback_->resize(fit(rect(view), previews_.info->size));
    }
    InvalidateRect(window_, nullptr, FALSE);
    InvalidateRect(viewport_, nullptr, FALSE);
}

void ClipEditor::paint_timeline(Painter& pen) {
    if (timeline_.empty()) return;
    pen.round(timeline_, 4 * dpi_ / 96.0f, palette_.hover);
    for (size_t i = 0; i < filmstrip_.size(); ++i) {
        if (!filmstrip_[i] && previews_.thumbnails[i]) filmstrip_[i] = make_bitmap(pen.target(), *previews_.thumbnails[i]);
        if (!filmstrip_[i]) continue;
        Rect slice = {timeline_.left + static_cast<int>(i) * timeline_.width() / static_cast<int>(filmstrip_.size()), timeline_.top,
            timeline_.left + static_cast<int>(i + 1) * timeline_.width() / static_cast<int>(filmstrip_.size()), timeline_.bottom};
        const auto size = filmstrip_[i]->GetPixelSize();
        const auto whole = fit(slice, {static_cast<int>(size.width), static_cast<int>(size.height)});
        const auto dest = box(whole);
        pen.target().DrawBitmap(filmstrip_[i].Get(), &dest, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    if (!ready_) return;
    const auto start = frame_x(range_.start), end = frame_x(range_.end);
    const auto r = std::max(2, dip(5, dpi_));
    pen.fill({timeline_.left, timeline_.top, start, timeline_.bottom}, color(0x88000000));
    pen.fill({end, timeline_.top, timeline_.right, timeline_.bottom}, color(0x88000000));
    pen.border({start, timeline_.top, end, timeline_.bottom}, palette_.blue, static_cast<float>(dip(2, dpi_)));
    for (auto x : {start, end}) {
        pen.round({x - r, timeline_.top, x + r, timeline_.bottom}, 3.0f, palette_.blue);
        pen.line({x, timeline_.top + dip(9, dpi_)}, {x, timeline_.bottom - dip(9, dpi_)}, palette_.on_blue, 1.0f);
    }
    const int x = frame_x(playhead_);
    pen.line({x, timeline_.top - dip(3, dpi_)}, {x, timeline_.bottom + dip(3, dpi_)}, palette_.ink, 2.0f);
}

void ClipEditor::paint() {
    if (!surface_.open(graphics_, window_, {}, false)) return;
    Painter pen(*surface_.target.Get(), graphics_);
    pen.target().BeginDraw();
    pen.target().Clear(palette_.panel);
    paint_timeline(pen);
    if (FAILED(pen.target().EndDraw())) {
        for (auto& tile : filmstrip_) tile.Reset();
        surface_.reset();
    }
}

void ClipEditor::paint_frame() {
    if (playback_ || !frame_surface_.open(graphics_, viewport_, {}, false)) return;
    auto& target = *frame_surface_.target.Get();
    if (!displayed_frame_ && previews_.frame) displayed_frame_ = make_bitmap(target, *previews_.frame);
    target.BeginDraw();
    target.Clear(color(0xff090b10));
    if (displayed_frame_) {
        RECT client{};
        GetClientRect(viewport_, &client);
        const auto size = displayed_frame_->GetPixelSize();
        const auto dest = box(fit(rect(client), {static_cast<int>(size.width), static_cast<int>(size.height)}));
        target.DrawBitmap(displayed_frame_.Get(), &dest, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    if (FAILED(target.EndDraw())) { displayed_frame_.Reset(); frame_surface_.reset(); }
}

void ClipEditor::previews_ready() {
    auto latest = preview_worker_.latest();
    const bool first_info = !ready_ && latest.info.has_value();
    const bool new_error = FAILED(latest.status) && SUCCEEDED(previews_.status);
    const bool new_thumbnails = latest.thumbnails != previews_.thumbnails;
    if (latest.frame != previews_.frame) {
        displayed_frame_.Reset();
        InvalidateRect(viewport_, nullptr, FALSE);
    }
    previews_ = std::move(latest);
    if (first_info) {
        ready_ = true;
        range_ = {0, previews_.info->duration};
        if (format_ == RecordingFormat::Gif) can_play_ = SUCCEEDED(previews_.status);
        if (playback_) layout();
    }
    if (new_error) {
        preview_error_ = true;
        if (format_ == RecordingFormat::Gif) playback_failed();
    }
    if (first_info || new_error) update();
    else if (new_thumbnails) {
        const auto area = native(timeline_);
        InvalidateRect(window_, &area, FALSE);
    }
}

void ClipEditor::update() {
    if (!controls_[Status]) return;
    EnableWindow(controls_[Play], can_play_ && ready_ && !exporting_);
    EnableWindow(controls_[Mute], can_play_ && ready_ && previews_.info && previews_.info->audio && !exporting_);
    ShowWindow(controls_[Mute], format_ == RecordingFormat::Mp4 ? SW_SHOWNA : SW_HIDE);
    for (auto id : {Seek, Start, End, Reset}) EnableWindow(controls_[id], ready_ && !exporting_);
    EnableWindow(controls_[Save], (ready_ || preview_error_) && !exporting_);
    SetWindowTextW(controls_[Play], playing_ ? prefs_.label(L"暂停", L"Pause") : prefs_.label(L"播放", L"Play"));
    SendMessageW(controls_[Seek], TBM_SETPOS, TRUE, slider_position(playhead_));
    SendMessageW(controls_[Start], TBM_SETPOS, TRUE, slider_position(range_.start));
    SendMessageW(controls_[End], TBM_SETPOS, TRUE, slider_position(range_.end));
    std::wstring status;
    if (exporting_) status = prefs_.label(L"正在导出…", L"Exporting…");
    else if (preview_error_ && !ready_) status = prefs_.label(L"预览不可用，可以保存原始录屏。", L"Preview unavailable. You can save the original.");
    else if (!ready_) status = prefs_.label(L"正在读取录屏…", L"Loading recording…");
    else {
        status = time_label(range_.start) + L"  →  " + time_label(range_.end) + L"  ·  " + time_label(range_.end - range_.start);
        if (preview_error_) status += prefs_.label(L"  ·  播放不可用", L"  ·  Playback unavailable");
    }
    SetWindowTextW(controls_[Status], status.c_str());
    InvalidateRect(window_, nullptr, FALSE);
}

int ClipEditor::slider_position(int64_t time) const {
    return ready_ ? static_cast<int>(std::clamp(static_cast<double>(time) / previews_.info->duration * slider_steps, 0.0,
                                               static_cast<double>(slider_steps)) + 0.5) : 0;
}

int64_t ClipEditor::slider_time(HWND control) const {
    const auto position = SendMessageW(control, TBM_GETPOS, 0, 0);
    return ready_ ? static_cast<int64_t>(static_cast<double>(position) * previews_.info->duration / slider_steps + 0.5) : 0;
}

int64_t ClipEditor::at_x(int x) const {
    if (!ready_ || timeline_.empty()) return 0;
    const auto offset = std::clamp(x, timeline_.left, timeline_.right) - timeline_.left;
    return static_cast<int64_t>(static_cast<double>(offset) * previews_.info->duration / timeline_.width() + 0.5);
}

int ClipEditor::frame_x(int64_t time) const {
    return ready_ ? timeline_.left + static_cast<int>(static_cast<double>(time) * timeline_.width() / previews_.info->duration + 0.5) : timeline_.left;
}

void ClipEditor::change_range(Drag part, int64_t time) {
    if (!ready_ || exporting_) return;
    pause();
    const auto duration = previews_.info->duration;
    const auto minimum = std::min<int64_t>(duration, media_second / 50);
    if (part == Drag::Start) { range_.start = std::clamp(time, int64_t{0}, range_.end - minimum); time = range_.start; }
    if (part == Drag::End) { range_.end = std::clamp(time, range_.start + minimum, duration); time = range_.end; }
    seek(time);
}

void ClipEditor::seek(int64_t time) {
    if (!ready_) return;
    playhead_ = std::clamp(time, int64_t{0}, previews_.info->duration - 1);
    if (playback_) {
        pending_seek_ = active_seek_ == playhead_ ? std::nullopt : std::optional{playhead_};
        send_pending_seek();
    }
    if (format_ == RecordingFormat::Gif) preview_worker_.request(playhead_);
    update();
}

void ClipEditor::send_pending_seek() {
    if (!playback_ || !can_play_ || active_seek_ || !pending_seek_) return;
    const auto target = *std::exchange(pending_seek_, std::nullopt);
    if (target == playback_->position()) return;
    if (!playback_->seek(target)) { playback_failed(); return; }
    active_seek_ = target;
}

void ClipEditor::playback_failed() {
    pause();
    playback_.reset();
    can_play_ = false;
    active_seek_.reset();
    pending_seek_.reset();
    preview_error_ = true;
    InvalidateRect(viewport_, nullptr, FALSE);
    update();
}

void ClipEditor::play_pause() {
    if (playing_) { pause(); return; }
    if (!ready_ || !can_play_ || exporting_) return;
    if (playhead_ < range_.start || playhead_ >= range_.end - 1) seek(range_.start);
    if (!can_play_) return;
    // Play after the last asynchronous seek completes. An old position at
    // the trim end must not stop a new playback before its first frame.
    if (playback_ && !active_seek_ && !playback_->play()) { playback_failed(); return; }
    playback_start_ = playhead_;
    playback_tick_ = GetTickCount64();
    playing_ = SetTimer(window_, playback_timer, 33, nullptr) != 0;
    if (!playing_ && playback_) playback_->pause();
    update();
}

void ClipEditor::pause() {
    if (!playing_) return;
    if (playback_) playback_->pause();
    KillTimer(window_, playback_timer);
    playing_ = false;
    update();
}

void ClipEditor::tick() {
    if (!playing_ || active_seek_) return;
    const auto time = playback_ ? playback_->position() : playback_start_ + static_cast<int64_t>(GetTickCount64() - playback_tick_) * (media_second / 1000);
    if (time >= range_.end) { pause(); seek(range_.end); return; }
    playhead_ = std::max(range_.start, time);
    if (format_ == RecordingFormat::Gif) preview_worker_.request(playhead_);
    SendMessageW(controls_[Seek], TBM_SETPOS, TRUE, slider_position(playhead_));
    auto area = native(timeline_.inflated(dip(6, dpi_)));
    InvalidateRect(window_, &area, FALSE);
}

void ClipEditor::save() {
    if ((!ready_ && !preview_error_) || exporting_ || closing_) return;
    pause();
    HRESULT result{};
    auto destination = choose_recording_destination(window_, prefs_.folder, format_ == RecordingFormat::Gif, prefs_.chinese(), result);
    if (destination.empty()) {
        if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) show_save_error(FAILED(result) ? result : E_FAIL);
        return;
    }
    const auto range = ready_ ? range_ : ClipRange{0, 1};
    const auto duration = ready_ ? previews_.info->duration : 1;
    auto source = source_;
    exporting_ = true;
    update();
    try {
        exporter_ = std::jthread([window = window_, source = std::move(source), destination = std::move(destination),
                                 range, duration, format = format_](std::stop_token stop) {
            HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(status)) {
                try { status = export_clip(source, destination, format, range, duration, stop); }
                catch (const std::bad_alloc&) { status = E_OUTOFMEMORY; }
                catch (...) { status = E_FAIL; }
                CoUninitialize();
            }
            PostMessageW(window, export_done, static_cast<WPARAM>(status), 0);
        });
    } catch (...) { export_complete(E_FAIL); }
}

void ClipEditor::export_complete(HRESULT result) {
    if (exporter_.joinable()) exporter_.join();
    exporting_ = false;
    if (SUCCEEDED(result) || close_after_export_) { close(); return; }
    update();
    show_save_error(result);
}

void ClipEditor::show_save_error(HRESULT result) {
    wchar_t code[24]{};
    swprintf_s(code, L" (0x%08lX)", static_cast<unsigned long>(result));
    const auto text = std::wstring(prefs_.label(L"无法导出录屏。", L"Couldn't export the recording.")) + code;
    MessageBoxW(window_, text.c_str(), L"WSnip", MB_ICONWARNING | MB_OK);
}

void ClipEditor::close() {
    if (closing_) return;
    if (exporting_) {
        close_after_export_ = true;
        exporter_.request_stop();
        return;
    }
    closing_ = true;
    pause();
    ShowWindow(window_, SW_HIDE);
    PostMessageW(host_, clip_editor_done, 0, reinterpret_cast<LPARAM>(window_));
}

bool ClipEditor::route(MSG& message) {
    if (closing_ || !window_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if (message.message == WM_KEYDOWN) {
        const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (message.wParam == VK_ESCAPE) { close(); return true; }
        if (control && message.wParam == 'S') { save(); return true; }
        if (message.wParam == VK_SPACE && (message.hwnd == window_ || message.hwnd == viewport_ ||
            message.hwnd == controls_[Seek] || message.hwnd == controls_[Start] || message.hwnd == controls_[End])) {
            if (!(message.lParam & (1L << 30))) play_pause();
            return true;
        }
    }
    return IsDialogMessageW(window_, &message) != FALSE;
}

LRESULT CALLBACK ClipEditor::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* instance = static_cast<ClipEditor*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(instance));
    }
    auto* self = reinterpret_cast<ClipEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try { return self->message(hwnd, msg, wp, lp); }
    catch (...) { return msg == WM_NCCREATE ? FALSE : DefWindowProcW(hwnd, msg, wp, lp); }
}

LRESULT ClipEditor::message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd == viewport_) {
        if (msg == WM_ERASEBKGND) return TRUE;
        if (msg == WM_PAINT) {
            PAINTSTRUCT paint_state{};
            BeginPaint(hwnd, &paint_state);
            EndPaint(hwnd, &paint_state);
            paint_frame();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT state{};
        BeginPaint(hwnd, &state);
        EndPaint(hwnd, &state);
        if (hwnd == window_) paint();
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBkColor(dc, rgb(palette_.panel));
        SetTextColor(dc, rgb(palette_.ink));
        return reinterpret_cast<LRESULT>(background_);
    }
    case WM_GETMINMAXINFO: {
        auto& limit = *reinterpret_cast<MINMAXINFO*>(lp);
        limit.ptMinTrackSize = {dip(480, dpi_), dip(360, dpi_)};
        return 0;
    }
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        const auto area = rect(*reinterpret_cast<const RECT*>(lp));
        if (const auto font = CreateFontW(-dip(13, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                          DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI")) {
            for (const auto control : controls_) if (control) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            if (font_) DeleteObject(font_);
            font_ = font;
        }
        SetWindowPos(hwnd, nullptr, area.left, area.top, area.width(), area.height(), SWP_NOACTIVATE | SWP_NOZORDER);
        layout();
        return 0;
    }
    case WM_SIZE: if (wp != SIZE_MINIMIZED) layout(); return 0;
    case WM_HSCROLL: {
        const auto control = reinterpret_cast<HWND>(lp);
        if (control == controls_[Seek]) change_range(Drag::Playhead, slider_time(control));
        else if (control == controls_[Start]) change_range(Drag::Start, slider_time(control));
        else if (control == controls_[End]) change_range(Drag::End, slider_time(control));
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const Point cursor{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!ready_ || exporting_ || !timeline_.inflated(dip(5, dpi_)).contains(cursor)) break;
        const auto left = std::abs(cursor.x - frame_x(range_.start)), right = std::abs(cursor.x - frame_x(range_.end));
        const auto radius = dip(8, dpi_);
        if (std::min(left, right) > radius) drag_ = Drag::Playhead;
        else drag_ = left <= right ? Drag::Start : Drag::End;
        SetCapture(window_);
        change_range(drag_, at_x(cursor.x));
        return 0;
    }
    case WM_MOUSEMOVE:
        if (drag_ != Drag::None && GetCapture() == window_) change_range(drag_, at_x(GET_X_LPARAM(lp)));
        return 0;
    case WM_LBUTTONUP:
        if (drag_ != Drag::None) { change_range(drag_, at_x(GET_X_LPARAM(lp))); ReleaseCapture(); }
        return 0;
    case WM_CAPTURECHANGED: drag_ = Drag::None; return 0;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED) break;
        switch (LOWORD(wp) - button_base) {
        case Play: play_pause(); return 0;
        case Mute: if (playback_) playback_->mute(SendMessageW(controls_[Mute], BM_GETCHECK, 0, 0) == BST_CHECKED); return 0;
        case Reset: if (ready_) { pause(); range_ = {0, previews_.info->duration}; seek(0); } return 0;
        case Save: save(); return 0;
        case Close: close(); return 0;
        }
        break;
    case clip_playback_event:
        if (!playback_) return 0;
        if (wp == MF_MEDIA_ENGINE_EVENT_CANPLAY) {
            can_play_ = true;
            send_pending_seek();
            layout();
            update();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_SEEKED && active_seek_) {
            active_seek_.reset();
            send_pending_seek();
            if (playing_ && !active_seek_ && playback_ && !playback_->play()) playback_failed();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_ENDED && playing_ && !active_seek_) {
            pause();
            playhead_ = range_.end;
            update();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_ERROR) {
            playback_failed();
        }
        return 0;
    case clip_previews_ready: previews_ready(); return 0;
    case WM_TIMER: if (wp == playback_timer) tick(); return 0;
    case export_done: export_complete(static_cast<HRESULT>(wp)); return 0;
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace wsnip::win
