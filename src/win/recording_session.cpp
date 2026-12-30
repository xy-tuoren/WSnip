#include "win/recording_session.hpp"
#include "win/messages.hpp"
#include "win/recording_channel.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <cwchar>

namespace wsnip::win {
namespace {
constexpr auto window_class = L"WSnip.Recording";
constexpr int button_base = 480;
constexpr int panel_width = 432;
constexpr int panel_height = 98;

LRESULT CALLBACK pause_button_proc(HWND button, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    // A second press on the owner-drawn button can be a quick resume.
    if (message == WM_LBUTTONDBLCLK) message = WM_LBUTTONDOWN;
    return DefSubclassProc(button, message, wp, lp);
}

bool show_topmost(HWND hwnd) {
    return SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
}

int refresh_rate(Point where) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    const auto monitor = MonitorFromPoint({where.x, where.y}, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info)) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency >= 24) return static_cast<int>(mode.dmDisplayFrequency);
    return 60;
}

std::filesystem::path reserve_recording_file(const std::filesystem::path& staging, RecordingFormat format) {
    auto file = recording_channel::media_path(staging, false, format == RecordingFormat::Gif);
    const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    CloseHandle(handle);
    return file;
}
} // namespace

Rect recording_controls_bounds(Rect region, Rect work, int dpi) {
    return recording_panel_bounds(region, work, {dip(panel_width, dpi), dip(panel_height, dpi)}, dip(9, dpi));
}

RecordingSession::RecordingSession(HWND host, Rect region, const Preferences& prefs, std::filesystem::path staging,
                                   std::function<bool(RecordingFormat)> remember_format)
    : host_(host), region_(region), palette_(Palette::load(prefs.appearance)),
      theme_(UiTheme::load(prefs.appearance, prefs.surface_style)), prefs_(prefs),
      remember_format_(std::move(remember_format)), committed_format_(prefs.recording_format), staging_(std::move(staging)) {}

RecordingSession::~RecordingSession() {
    set_sleep_inhibited(false);
    remove_adjust_window();
    stop_visuals();
    worker_.cancel();
    // On normal completion the worker has already closed both codec and file.
    // On app shutdown defer deleting a file still held by the encoder until join.
    worker_.join();
    if (panel_) {
        set_drawing_accessibility(false);
        DestroyWindow(panel_);
    }
    if (frame_) DestroyWindow(frame_);
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (!temporary_.empty()) DeleteFileW(temporary_.c_str());
}

bool RecordingSession::open() {
    const auto center = handle_point(region_, Handle::None);
    dpi_ = monitor_dpi(center);
    display_rate_ = refresh_rate(center);
    source_monitor_ = monitor_bounds(center);
    source_work_ = work_area(center);
    const auto bounds = recording_controls_bounds(region_, source_work_, dpi_);
    if (bounds.empty() || intersect(region_, source_monitor_) != region_) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = dispatch;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = window_class;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    constexpr auto panel_style = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    frame_ = CreateWindowExW(panel_style | WS_EX_TRANSPARENT | WS_EX_LAYERED, window_class, L"",
        WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, cls.hInstance, this);
    if (!frame_ || !SetLayeredWindowAttributes(frame_, 0, 255, LWA_ALPHA)) return false;
    set_excluded_from_capture(frame_);

    panel_ = CreateWindowExW(panel_style | WS_EX_CONTROLPARENT, window_class,
        prefs_.label(L"区域录屏", L"Region recording"), WS_POPUP | WS_CLIPCHILDREN,
        bounds.left, bounds.top, bounds.width(), bounds.height(), nullptr, nullptr, cls.hInstance, this);
    if (!panel_) return false;
    const bool covers_capture = !intersect(bounds, region_).empty();
    const auto rounded = CreateRoundRectRgn(0, 0, bounds.width() + 1, bounds.height() + 1, dip(15, dpi_), dip(15, dpi_));
    if (rounded && !SetWindowRgn(panel_, rounded, FALSE)) DeleteObject(rounded);
    apply_window_chrome(panel_, prefs_.appearance, prefs_.surface_style, SurfaceRole::FloatingPanel);
    background_ = CreateSolidBrush(to_colorref(theme_.bar_bg));
    font_ = CreateFontW(-dip(12, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!background_ || !build_controls() || !build_drawing_controls()) return false;
    if (!protect_controls() && covers_capture) return false;
    if (!layout_region(region_, true)) return false;
    refresh();
    return show_topmost(frame_) && show_topmost(panel_);
}

bool RecordingSession::build_controls() {
    const auto scale = [this](int value) { return dip(value, dpi_); };
    const auto child = [&](const wchar_t* kind, const wchar_t* title, DWORD flags, Rect r, int id = 0) {
        const auto hwnd = CreateWindowExW(0, kind, title, WS_CHILD | WS_VISIBLE | flags,
            scale(r.left), scale(r.top), scale(r.right) - scale(r.left), scale(r.bottom) - scale(r.top),
            panel_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
        if (hwnd) SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT)), FALSE);
        return hwnd;
    };
    const std::array names{prefs_.label(L"格式", L"Format"), prefs_.label(L"画质", L"Quality"),
                           prefs_.label(L"帧率", L"Frame rate"), prefs_.label(L"声音", L"Audio")};
    // Reserve the space occupied by the drop arrow even for 跟随屏幕.
    const std::array lefts{10, 80, 189, 285};
    const std::array rights{72, 181, 277, 422};
    for (size_t i = 0; i < combos_.size(); ++i) {
        labels_[i] = child(L"STATIC", names[i], SS_NOPREFIX, {lefts[i], 9, rights[i], 27});
        combos_[i] = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, {lefts[i], 31, rights[i], 163}, 330 + static_cast<int>(i));
        if (!labels_[i] || !combos_[i]) return false;
        install_modern_combo_subclass(combos_[i], prefs_.appearance, prefs_.surface_style, false);
    }
    const auto add = [&](HWND combo, const wchar_t* title) { SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title)); };
    add(combos_[0], L"MP4");
    add(combos_[0], L"GIF");
    add(combos_[3], prefs_.label(L"无声", L"Silent"));
    add(combos_[3], prefs_.label(L"系统声音", L"System audio"));
    add(combos_[3], prefs_.label(L"麦克风", L"Microphone"));
    add(combos_[3], prefs_.label(L"系统声音与麦克风", L"System + mic"));
    SendMessageW(combos_[0], CB_SETCURSEL, static_cast<WPARAM>(committed_format_), 0);
    const auto defaults = prefs_.recording_defaults.valid() ? prefs_.recording_defaults : RecordingDefaults{};
    options_.quality = defaults.mp4;
    options_.gif_preset = defaults.gif;
    mp4_rate_ = defaults.rate;
    load_format_choices();
    status_label_ = child(L"STATIC", L"", SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS, {});
    adjust_hint_ = child(L"STATIC", prefs_.label(L"拖动框内移动，拖动手柄缩放。方向键移动，Shift+方向键缩放，回车录制。",
        L"Drag to move or resize. Arrows move, Shift+arrows resize, Enter records."), SS_NOPREFIX, {12, 93, 422, 116});
    for (auto i : {Draw, AdjustArea, StartPause, Trim, Copy, Finish, Cancel}) {
        buttons_[i] = child(L"BUTTON", L"", BS_OWNERDRAW | WS_TABSTOP, {0, 0, 1, 1}, button_base + i);
        if (!buttons_[i]) return false;
    }
    return status_label_ && adjust_hint_ && SetWindowSubclass(buttons_[StartPause], pause_button_proc, 1, 0);
}

void RecordingSession::load_format_choices() {
    const auto add = [&](size_t index, const std::wstring& label) {
        SendMessageW(combos_[index], CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    };
    SendMessageW(combos_[1], CB_RESETCONTENT, 0, 0);
    SendMessageW(combos_[2], CB_RESETCONTENT, 0, 0);
    const bool video = committed_format_ == RecordingFormat::Mp4;
    if (video) {
        SetWindowTextW(labels_[1], prefs_.label(L"画质", L"Quality"));
        add(1, prefs_.label(L"标准", L"Standard"));
        add(1, prefs_.label(L"高清", L"High"));
        add(1, prefs_.label(L"原画", L"Original"));
        add(2, L"30 FPS");
        add(2, L"60 FPS");
        add(2, prefs_.label(L"跟随屏幕", L"Display"));
        SendMessageW(combos_[1], CB_SETCURSEL, static_cast<WPARAM>(options_.quality), 0);
        SendMessageW(combos_[2], CB_SETCURSEL, static_cast<WPARAM>(mp4_rate_), 0);
    } else {
        SetWindowTextW(labels_[1], prefs_.label(L"长边 / 帧率", L"Max px / FPS"));
        for (const auto& profile : gif_recording_profiles) {
            add(1, std::to_wstring(profile.long_side) + L" / " + std::to_wstring(profile.fps));
            add(2, std::to_wstring(profile.fps) + L" FPS");
        }
        SendMessageW(combos_[1], CB_SETCURSEL, static_cast<WPARAM>(options_.gif_preset), 0);
        SendMessageW(combos_[2], CB_SETCURSEL, static_cast<WPARAM>(options_.gif_preset), 0);
    }
    // A GIF must never display the previous microphone or MP4 frame rate.
    // Keep the user's MP4 audio choice only until this recording panel closes.
    SendMessageW(combos_[3], CB_SETCURSEL, video ? static_cast<WPARAM>(mp4_audio_) : 0, 0);
    EnableWindow(combos_[2], video);
    EnableWindow(combos_[3], video);
}

void RecordingSession::read_options() {
    const auto selection = [&](size_t field, LRESULT max) {
        return std::clamp<LRESULT>(SendMessageW(combos_[field], CB_GETCURSEL, 0, 0), 0, max);
    };
    options_.format = committed_format_;
    options_.show_cursor = prefs_.recording_cursor;
    if (options_.format == RecordingFormat::Gif) {
        const auto preset = selection(1, static_cast<LRESULT>(gif_recording_profiles.size() - 1));
        options_.gif_preset = static_cast<GifRecordingPreset>(preset);
        options_.audio = RecordingAudio::None;
        options_.frames_per_second = recording_rate(options_, display_rate_);
        SendMessageW(combos_[2], CB_SETCURSEL, static_cast<WPARAM>(preset), 0);
    } else {
        options_.quality = static_cast<RecordingQuality>(selection(1, 2));
        mp4_rate_ = static_cast<RecordingFrameRate>(selection(2, 2));
        options_.frames_per_second = std::array{30, 60, 0}[static_cast<size_t>(mp4_rate_)];
        mp4_audio_ = static_cast<RecordingAudio>(selection(3, 3));
        options_.audio = mp4_audio_;
    }
}

void RecordingSession::format_changed(WORD notice) {
    const auto combo = combos_[0];
    switch (notice) {
    case CBN_DROPDOWN: format_list_open_ = true; return;
    case CBN_CLOSEUP: format_list_open_ = false; return;
    case CBN_SELCHANGE:
        // Arrow keys also change a closed combo. An open list is only a preview until accepted.
        if (format_list_open_) return;
        [[fallthrough]];
    case CBN_SELENDOK: {
        const auto index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        if (index == CB_ERR) return;
        const auto format = static_cast<RecordingFormat>(index);
        if (format != committed_format_) {
            format_save_failed_ = !remember_format_(format);
            if (!format_save_failed_) {
                committed_format_ = format;
                load_format_choices();
            }
        }
        break;
    }
    case CBN_SELENDCANCEL: break;
    default: return;
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(committed_format_), 0);
    refresh();
}

void RecordingSession::refresh() {
    const auto scale = [this](int value) { return dip(value, dpi_); };
    const bool setup = configuring();
    const bool adjusting = stage_ == Stage::Adjust;
    const bool countdown = stage_ == Stage::Countdown;
    const bool active = stage_ == Stage::Active;
    const bool paused = stage_ == Stage::Paused;
    const bool starting = stage_ == Stage::Starting;
    const bool encoding = stage_ == Stage::Encoding;
    const bool closing = stage_ == Stage::Closing;
    for (size_t i = 0; i < combos_.size(); ++i) {
        ShowWindow(labels_[i], setup ? SW_SHOWNA : SW_HIDE);
        ShowWindow(combos_[i], setup ? SW_SHOWNA : SW_HIDE);
    }
    if (setup) read_options();
    const auto place = [&](Button id, int x, int y, int w, const wchar_t* caption, bool visible) {
        const auto button = buttons_[id];
        SetWindowTextW(button, caption);
        SetWindowPos(button, nullptr, scale(x), scale(y), scale(w), scale(29), SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(button, visible ? SW_SHOWNA : SW_HIDE);
        InvalidateRect(button, nullptr, FALSE);
    };
    const wchar_t* start = prefs_.label(L"录制", L"Record");
    if (countdown) start = prefs_.label(L"立即录制", L"Start now");
    else if (active) start = prefs_.label(L"暂停", L"Pause");
    else if (paused) start = prefs_.label(L"继续", L"Resume");
    const bool running = active || paused;
    const bool drawing = running && ink_ && ink_->drawing();
    const int row = drawing ? 64 : 55;
    const int setup_row = setup ? 58 : 34;
    place(AdjustArea, 167, setup_row, 90, adjusting ? prefs_.label(L"完成微调", L"Done adjusting") :
          prefs_.label(L"微调范围", L"Adjust area"), setup || countdown);
    place(StartPause, running ? 106 : 263, running ? row : setup_row, running ? 62 : 78, start, setup || countdown || running);
    place(Trim, 174, row, 60, prefs_.label(L"裁剪…", L"Trim…"), running);
    place(Copy, 240, row, 54, prefs_.label(L"复制", L"Copy"), running);
    place(Finish, 300, row, 58, prefs_.label(L"保存…", L"Save…"), running);
    place(Cancel, running ? 364 : 352, running ? row : setup_row,
          running ? 58 : 69, prefs_.label(L"取消", L"Cancel"), !encoding && !closing);
    place(Draw, 10, row, 90, drawing ? prefs_.label(L"退出标注", L"Exit drawing") : prefs_.label(L"实时标注", L"Draw"), running);
    EnableWindow(buttons_[Draw], active || paused);
    ShowWindow(status_label_, drawing ? SW_HIDE : SW_SHOWNA);
    ShowWindow(adjust_hint_, adjusting ? SW_SHOWNA : SW_HIDE);
    SetWindowPos(status_label_, nullptr, scale(12), scale(running ? 12 : setup_row),
                 scale(running ? 181 : 150), scale(29), SWP_NOZORDER | SWP_NOACTIVATE);
    refresh_drawing_controls();
    tick();
    if (frame_) InvalidateRect(frame_, nullptr, FALSE);
    if (starting || encoding || closing || paused) KillTimer(panel_, update_timer);
}

bool RecordingSession::route(MSG& msg) {
    if (stage_ == Stage::Closed || !panel_ || (msg.hwnd != panel_ && !IsChild(panel_, msg.hwnd))) return false;
    const bool text_editing = editing_text_ && msg.hwnd == text_controls_[0];
    const bool drop_open = msg.message == WM_KEYDOWN &&
        (std::ranges::any_of(combos_, [](HWND combo) { return SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0; }) ||
        (ink_ && ink_->drawing() && (SendMessageW(styles_[0], CB_GETDROPPEDSTATE, 0, 0) ||
                                     SendMessageW(styles_[1], CB_GETDROPPEDSTATE, 0, 0))));
    if (drop_open) return false;
    if (adjust_keys(msg)) return true;
    if (route_drawing(msg)) return true;
    if (text_editing && msg.message == WM_KEYDOWN && (msg.wParam == VK_RETURN || msg.wParam == VK_ESCAPE)) return false;
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
        if (editing_text_) end_text(false);
        else cancel();
        return true;
    }
    if (!text_editing && msg.message == WM_KEYDOWN && msg.wParam == VK_SPACE &&
        (stage_ == Stage::Active || stage_ == Stage::Paused) &&
        !(msg.lParam & (1L << 30)) &&
        (msg.hwnd == panel_ || msg.hwnd == buttons_[StartPause] || msg.hwnd == status_label_)) {
        primary_action();
        return true;
    }
    if (!text_editing && msg.message == WM_KEYDOWN && msg.wParam == 'C' && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) < 0) {
        finish(Output::Copy);
        return true;
    }
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000)) {
        finish();
        return true;
    }
    return IsDialogMessageW(panel_, &msg) != FALSE;
}

void RecordingSession::invoke() {
    if (stage_ == Stage::Active || stage_ == Stage::Paused) { finish(); return; }
    if (configuring() || stage_ == Stage::Countdown) focus_controls();
}

void RecordingSession::focus_controls() {
    if (!panel_ || stage_ == Stage::Closed) return;
    const auto foreground = GetForegroundWindow();
    if (foreground && foreground != panel_ && foreground != host_) previous_focus_ = foreground;
    SetForegroundWindow(panel_);
    if (GetForegroundWindow() != panel_) return;
    if (editing_text_) SetFocus(text_controls_[0]);
    else if (ink_ && ink_->drawing()) {
        const auto item = std::ranges::find(recording_tools, ink_->tool());
        if (item != recording_tools.end()) SetFocus(tools_[item - recording_tools.begin()]);
    } else SetFocus(buttons_[stage_ == Stage::Active ? Draw : StartPause]);
}

LRESULT CALLBACK RecordingSession::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<RecordingSession*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<RecordingSession*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    try { return self->message(hwnd, msg, wp, lp); }
    catch (...) { self->cancel(); return msg == WM_NCCREATE ? FALSE : 0; }
}

LRESULT RecordingSession::message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (hwnd == adjust_window_) return adjust_message(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_NCHITTEST: if (hwnd == frame_) return HTTRANSPARENT; break;
    case WM_MOUSEACTIVATE:
        if (hwnd == panel_ && (configuring() || stage_ == Stage::Countdown || (ink_ && ink_->drawing()))) {
            const auto foreground = GetForegroundWindow();
            if (foreground && foreground != panel_ && foreground != host_) previous_focus_ = foreground;
            return MA_ACTIVATE;
        }
        return MA_NOACTIVATE;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        if (hwnd == frame_) {
            const bool recording = stage_ == Stage::Active;
            SetDCBrushColor(dc, to_colorref(recording && !high_contrast() ? color(0xffe83b53) : theme_.accent));
            paint_frame(dc, paint.rcPaint);
        } else {
            paint_panel_bg(dc);
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBkColor(dc, to_colorref(theme_.bar_bg));
        SetTextColor(dc, to_colorref(theme_.ink_primary));
        return reinterpret_cast<LRESULT>(background_);
    }
    case WM_NOTIFY:
        if (lp && !theme_.contrast) {
            const auto& hdr = *reinterpret_cast<const NMHDR*>(lp);
            if (hdr.code == NM_CUSTOMDRAW) {
                const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
                if (draw.dwDrawStage == CDDS_PREPAINT &&
                    draw_themed_button_cd(draw, font_, theme_, dpi_, theme_.bar_bg, false, false, UiGlyph::None, &ui_painter_))
                    return CDRF_SKIPDEFAULT;
            }
        }
        break;
    case WM_DRAWITEM:
        if (const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lp); item && item->CtlType == ODT_BUTTON) {
            paint_button(*item);
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if (lp && drawing_command(wp)) return 0;
        if (configuring() && lp && reinterpret_cast<HWND>(lp) == combos_[0]) format_changed(HIWORD(wp));
        else if (configuring() && lp && (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_CLOSEUP)) refresh();
        else if (HIWORD(wp) == BN_CLICKED && lp) {
            switch (LOWORD(wp) - button_base) {
            case AdjustArea: toggle_adjustment(); break;
            case StartPause: primary_action(); break;
            case Finish: finish(); break;
            case Trim: finish(Output::Edit); break;
            case Copy: finish(Output::Copy); break;
            case Cancel: cancel(); break;
            case Draw: toggle_drawing(); break;
            }
        }
        return 0;
    case WM_INPUT: if (hwnd == panel_) raw_input(reinterpret_cast<HRAWINPUT>(lp)); break;
    case WM_TIMER:
        if (wp == update_timer) tick();
        if (wp == visual_timer) tick_visuals();
        return 0;
    case recording_started:
        if (stage_ == Stage::Starting) {
            stage_ = Stage::Active;
            set_sleep_inhibited(true);
            last_disk_check_ = GetTickCount64();
            sync_input();
            refresh();
            SetTimer(panel_, update_timer, 200, nullptr);
        }
        return 0;
    case recording_stopped:
        if (worker_started_ && stage_ != Stage::Closed) {
            close(stage_ == Stage::Closing ? S_FALSE : static_cast<HRESULT>(wp));
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND && (stage_ == Stage::Active || stage_ == Stage::Paused)) {
            finish(Output::Save);
            return TRUE;
        }
        break;
    case WM_CLOSE: case WM_DISPLAYCHANGE: cancel(); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void RecordingSession::paint_panel_bg(HDC dc) const {
    RECT client{};
    GetClientRect(panel_, &client);
    if (theme_.contrast) {
        FillRect(dc, &client, background_ ? background_ : GetSysColorBrush(COLOR_WINDOW));
        return;
    }
    if (auto* target = ui_painter_.begin(dc, client)) {
        const float scale = dpi_ / 96.0f;
        const float w = static_cast<float>(client.right), h = static_cast<float>(client.bottom);
        const float cr = 13.0f * scale;
        target->Clear(theme_.bar_bg);
        const D2D1_RECT_F r = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f);
        auto* br = ui_painter_.brush(theme_.porcelain_bottom);
        D2D1_GRADIENT_STOP stops[2]{{0.0f, theme_.porcelain_top}, {1.0f, theme_.porcelain_bottom}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> grad;
        if (SUCCEEDED(target->CreateGradientStopCollection(stops, 2, &coll)) &&
            SUCCEEDED(target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
                D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, h)), coll.Get(), &grad))) {
            target->FillRoundedRectangle(D2D1::RoundedRect(r, cr, cr), grad.Get());
        } else {
            target->FillRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br);
        }
        // Subtle specular top bevel + crisp hairline border.
        br->SetColor(theme_.border_strong);
        target->DrawRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br, std::max(1.0f, 1.0f * scale));
        // Live recording dot on the top-left edge during active/paused capture.
        if (stage_ == Stage::Active || stage_ == Stage::Paused) {
            const D2D1_COLOR_F dot = stage_ == Stage::Active ? color(0xffe83b53) : theme_.warning;
            br->SetColor(dot);
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(7.0f * scale, 26.0f * scale), 3.2f * scale, 3.2f * scale), br);
        }
        ui_painter_.end();
    } else if (background_) {
        FillRect(dc, &client, background_);
    }
}

void RecordingSession::paint_button(const DRAWITEMSTRUCT& item) const {
    const auto primary = item.CtlID == button_base + StartPause && (configuring() || stage_ == Stage::Countdown);
    const auto active = item.CtlID == button_base + Draw && ink_ && ink_->drawing();
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = !disabled && (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    RECT area = item.rcItem;

    if (!theme_.contrast) {
        if (auto* target = ui_painter_.begin(item.hDC, area)) {
            const float scale = dpi_ / 96.0f;
            const float w = static_cast<float>(area.right - area.left);
            const float h = static_cast<float>(area.bottom - area.top);
            const D2D1_RECT_F box_f = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f);
            const float cr = std::min(6.5f * scale, std::min(w, h) * 0.45f);
            target->Clear(theme_.bar_bg);
            auto* br = ui_painter_.brush(theme_.control_bg);
            const D2D1_COLOR_F fill = primary ? (pressed ? color(0xffc92a42) : color(0xffe83b53))
                                    : active ? theme_.accent
                                    : disabled ? theme_.bar_bg
                                    : pressed ? theme_.active_soft_fill
                                    : theme_.control_bg;
            br->SetColor(fill);
            target->FillRoundedRectangle(D2D1::RoundedRect(box_f, cr, cr), br);
            br->SetColor(focused ? theme_.accent : (primary || active ? fill : theme_.border_strong));
            target->DrawRoundedRectangle(D2D1::RoundedRect(box_f, cr, cr), br, std::max(1.0f, 1.0f * scale));
            ui_painter_.end();
        }
        const auto old_font = font_ ? SelectObject(item.hDC, font_) : nullptr;
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, to_colorref(disabled ? theme_.ink_muted : (primary || active ? theme_.on_accent : theme_.ink_primary)));
        wchar_t label[64]{};
        GetWindowTextW(item.hwndItem, label, static_cast<int>(std::size(label)));
        DrawTextW(item.hDC, label, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (old_font) SelectObject(item.hDC, old_font);
        return;
    }

    const auto fill = primary || active ? palette_.blue : pressed ? palette_.selected : palette_.hover;
    SetDCBrushColor(item.hDC, to_colorref(fill));
    SetDCPenColor(item.hDC, to_colorref(fill));
    const auto brush = SelectObject(item.hDC, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(item.hDC, GetStockObject(DC_PEN));
    FillRect(item.hDC, &area, background_);
    RoundRect(item.hDC, area.left, area.top, area.right, area.bottom, dip(10, dpi_), dip(10, dpi_));
    SelectObject(item.hDC, pen);
    SelectObject(item.hDC, brush);
    const auto old_font = font_ ? SelectObject(item.hDC, font_) : nullptr;
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, to_colorref(disabled ? palette_.muted :
                              primary || active ? palette_.on_blue : palette_.ink));
    wchar_t label[64]{};
    GetWindowTextW(item.hwndItem, label, static_cast<int>(std::size(label)));
    DrawTextW(item.hDC, label, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (old_font) SelectObject(item.hDC, old_font);
    if (focused) {
        InflateRect(&area, -dip(2, dpi_), -dip(2, dpi_));
        DrawFocusRect(item.hDC, &area);
    }
}

void RecordingSession::primary_action() {
    switch (stage_) {
    case Stage::Configure: case Stage::Adjust:
        read_options();
        if (adjust_window_) {
            remove_adjust_window();
            if (!layout_region(region_, true)) { close(E_FAIL); return; }
        }
        stage_ = Stage::Countdown;
        deadline_ = GetTickCount64() + 3000;
        refresh();
        if (GetForegroundWindow() == panel_) SetFocus(buttons_[StartPause]);
        if (!SetTimer(panel_, update_timer, 100, nullptr)) start();
        break;
    case Stage::Countdown: start(); break;
    case Stage::Active:
        if (ink_ && ink_->drawing()) toggle_drawing();
        set_sleep_inhibited(false);
        worker_.pause(true);
        stage_ = Stage::Paused;
        clicks_.clear();
        badge_.reset();
        sync_input();
        publish_overlay();
        refresh();
        break;
    case Stage::Paused:
        worker_.pause(false);
        stage_ = Stage::Active;
        set_sleep_inhibited(true);
        sync_input();
        if (ink_) ink_changed();
        refresh();
        SetTimer(panel_, update_timer, 200, nullptr);
        break;
    default: break;
    }
}

void RecordingSession::start() {
    KillTimer(panel_, update_timer);
    RECT panel_bounds{};
    if (!GetWindowRect(panel_, &panel_bounds)) { close(E_FAIL); return; }
    if (!intersect(region_, rect(panel_bounds)).empty() && !protect_controls()) {
        controls_need_space_ = true;
        stage_ = Stage::Configure;
        refresh();
        if (GetForegroundWindow() == panel_) SetFocus(buttons_[AdjustArea]);
        return;
    }
    stage_ = Stage::Starting;
    refresh();
    if (GetForegroundWindow() == panel_ && previous_focus_ && IsWindow(previous_focus_)) SetForegroundWindow(previous_focus_);
    temporary_ = reserve_recording_file(staging_, options_.format);
    if (temporary_.empty()) { close(HRESULT_FROM_WIN32(ERROR_CANNOT_MAKE)); return; }
    options_.separate_audio_tracks = prefs_.recording_audio_tracks == RecordingAudioTrackMode::SeparateTracks;
    worker_started_ = worker_.start(panel_, region_, options_, display_rate_, dpi_, temporary_);
    if (!worker_started_) close(E_FAIL);
}

void RecordingSession::set_sleep_inhibited(bool inhibit) {
    if (sleep_inhibited_ == inhibit) return;
    sleep_inhibited_ = inhibit;
    SetThreadExecutionState(inhibit ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) : ES_CONTINUOUS);
}

bool RecordingSession::disk_space_low() const {
    constexpr ULONGLONG min_free_bytes = 512ull * 1024ull * 1024ull;
    const auto check_dir = [&](const std::filesystem::path& dir) {
        if (dir.empty()) return false;
        ULARGE_INTEGER avail{};
        return GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr) && avail.QuadPart < min_free_bytes;
    };
    return check_dir(staging_.parent_path()) || check_dir(prefs_.folder);
}

void RecordingSession::finish(Output output) {
    if (stage_ != Stage::Active && stage_ != Stage::Paused) return;
    set_sleep_inhibited(false);
    output_ = output;
    worker_.finish();
    stage_ = Stage::Encoding;
    stop_visuals();
    refresh();
}

void RecordingSession::cancel() {
    if (stage_ == Stage::Closed || stage_ == Stage::Closing || stage_ == Stage::Encoding) return;
    set_sleep_inhibited(false);
    if (worker_started_) {
        worker_.cancel();
        stage_ = Stage::Closing;
        stop_visuals();
        refresh();
        return;
    }
    close(S_FALSE);
}

void RecordingSession::close(HRESULT result) {
    if (stage_ == Stage::Closed) return;
    set_sleep_inhibited(false);
    status_ = result;
    stage_ = Stage::Closed;
    remove_adjust_window();
    stop_visuals();
    KillTimer(panel_, update_timer);
    ShowWindow(panel_, SW_HIDE);
    ShowWindow(frame_, SW_HIDE);
    PostMessageW(host_, recording_done, 0, reinterpret_cast<LPARAM>(panel_));
}

void RecordingSession::tick() {
    std::wstring status;
    const auto interrupted = stage_ == Stage::Active ? worker_.interrupted_audio() : RecordingAudio::None;
    if (configuring()) {
        const auto source = Point{region_.width(), region_.height()};
        const auto size = stage_ == Stage::Adjust ? source : recording_size(source, options_);
        status = std::to_wstring(size.x) + L" × " + std::to_wstring(size.y) + L" px";
        if (stage_ == Stage::Configure) status += L"  ·  " + std::to_wstring(recording_rate(options_, display_rate_, size)) + L" FPS";
        if (controls_need_space_) status = prefs_.label(L"请为操作栏留出框外空间", L"Leave room for controls");
        if (format_save_failed_) status = prefs_.label(L"录屏格式未能保存。", L"Couldn't save the recording format.");
    } else if (stage_ == Stage::Countdown) {
        const auto now = GetTickCount64();
        if (now >= deadline_) { start(); return; }
        status = prefs_.label(L"即将开始  ", L"Starts in  ");
        status += std::to_wstring((deadline_ - now + 999) / 1000);
    } else if (stage_ == Stage::Active || stage_ == Stage::Paused) {
        const auto elapsed = worker_.elapsed() / media_second;
        if (stage_ == Stage::Active) {
            if (options_.format == RecordingFormat::Gif && elapsed >= 30) {
                gif_cap_reached_ = true;
                finish(Output::Save);
                return;
            }
            const auto now = GetTickCount64();
            if (now - last_disk_check_ >= 5000) {
                last_disk_check_ = now;
                if (disk_space_low()) {
                    low_disk_stop_ = true;
                    finish(Output::Save);
                    return;
                }
            }
        }
        wchar_t clock[32]{};
        if (elapsed >= 3600) {
            swprintf_s(clock, L"%lld:%02lld:%02lld",
                       static_cast<long long>(elapsed / 3600),
                       static_cast<long long>((elapsed / 60) % 60),
                       static_cast<long long>(elapsed % 60));
        } else {
            swprintf_s(clock, L"%02lld:%02lld", static_cast<long long>(elapsed / 60), static_cast<long long>(elapsed % 60));
        }
        if (interrupted != RecordingAudio::None) {
            if (interrupted == RecordingAudio::Microphone) status = prefs_.label(L"麦克风中断  ", L"Mic interrupted  ");
            else if (interrupted == RecordingAudio::System) status = prefs_.label(L"系统声音中断  ", L"System audio lost  ");
            else status = prefs_.label(L"两路声音中断  ", L"Both sources lost  ");
            status += clock;
        } else if (drawing_failed_) {
            status = prefs_.label(L"实时标注不可用", L"Drawing unavailable");
        } else {
            status = stage_ == Stage::Paused ? prefs_.label(L"已暂停  ", L"Paused  ") : prefs_.label(L"录制中  ", L"Recording  ");
            status += clock;
            if (options_.audio == RecordingAudio::Microphone || options_.audio == RecordingAudio::Both)
                status += prefs_.label(L"  ·  麦克风", L"  ·  Mic");
            else if (options_.audio == RecordingAudio::System) status += prefs_.label(L"  ·  系统声音", L"  ·  Audio");
        }
    } else if (stage_ == Stage::Starting) status = prefs_.label(L"正在启动…", L"Starting…");
    else if (stage_ == Stage::Encoding) {
        status = low_disk_stop_ ? prefs_.label(L"磁盘空间不足，正在保存…", L"Low disk space, saving…")
               : gif_cap_reached_ ? prefs_.label(L"GIF 已达 30 秒上限，正在封装…", L"GIF 30s limit reached, finalizing…")
               : prefs_.label(L"正在封装…", L"Finalizing…");
    }
    else if (stage_ == Stage::Closing) status = prefs_.label(L"正在取消…", L"Cancelling…");
    if (status != displayed_status_) {
        displayed_status_ = std::move(status);
        SetWindowTextW(status_label_, displayed_status_.c_str());
    }
    if (audio_alert_ != interrupted) {
        audio_alert_ = interrupted;
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status_label_, OBJID_CLIENT, CHILDID_SELF);
    }
}

bool RecordingSession::save(HWND owner, std::filesystem::path& saved) const {
    saved.clear();
    return status_ != S_OK || save_recording_dialog(owner, temporary_, prefs_.folder, options_.format == RecordingFormat::Gif, prefs_.chinese(), saved);
}

} // namespace wsnip::win
