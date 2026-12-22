#include "win/clip_editor.hpp"
#include "win/clip_gif_export.hpp"
#include "win/recording_channel.hpp"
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
constexpr size_t edit_history_limit = 50;

std::wstring time_label(int64_t time) {
    wchar_t text[40]{};
    const auto tenths = time / (media_second / 10);
    swprintf_s(text, L"%02lld:%02lld.%lld", static_cast<long long>(tenths / 600),
               static_cast<long long>((tenths / 10) % 60), static_cast<long long>(tenths % 10));
    return text;
}

} // namespace

ClipEditor::ClipEditor(HWND host, std::filesystem::path source, RecordingFormat format, const Preferences& prefs,
                       std::filesystem::path staging, PinFrame pin_frame, Saved saved, Copied copied)
    : host_(host), source_(std::move(source)), staging_(std::move(staging)), format_(format), prefs_(prefs),
      palette_(Palette::load(prefs.appearance)), theme_(UiTheme::load(prefs.appearance, prefs.surface_style)),
      pin_frame_(std::move(pin_frame)), saved_(std::move(saved)), copied_(std::move(copied)) {}

ClipEditor::~ClipEditor() {
    preview_worker_.stop();
    if (worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    playback_.reset();
    if (window_) {
        if (cropping_) set_crop_accessibility(false);
        DestroyWindow(window_);
    }
    if (font_) DeleteObject(font_);
    if (background_) DeleteObject(background_);
    if (owns_source_) DeleteFileW(source_.c_str());
    if (!clipboard_output_.empty()) DeleteFileW(clipboard_output_.c_str());
}

bool ClipEditor::open() {
    if (!graphics_.open()) return false;
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(101));
    cls.hIconSm = cls.hIcon;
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
    apply_window_chrome(window_, prefs_.appearance, prefs_.surface_style, SurfaceRole::Window);
    background_ = CreateSolidBrush(to_colorref(theme_.canvas_bg));
    viewport_ = CreateWindowExW(0, viewport_class, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, 1, 1, window_, nullptr, cls.hInstance, this);
    if (!background_ || !viewport_ || !controls()) return false;
    for (auto id : {OutputFormat, GifQuality, Speed})
        install_modern_combo_subclass(controls_[id], prefs_.appearance, prefs_.surface_style, false);
    font_ = CreateFontW(-dip(13, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (font_) for (const auto control : controls_) SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
    layout();
    update();
    if (format_ == RecordingFormat::Mp4) {
        playback_viewport_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_DISABLED | SS_BLACKRECT,
            0, 0, 1, 1, viewport_, nullptr, cls.hInstance, nullptr);
        if (playback_viewport_) {
            playback_.emplace();
            if (!playback_->open(window_, playback_viewport_, source_)) playback_.reset();
        }
        preview_error_ = !playback_;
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

HWND ClipEditor::make_control(Control id, const wchar_t* kind, const wchar_t* caption, DWORD style) {
    return controls_[id] = CreateWindowExW(0, kind, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1, window_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_base + id)), GetModuleHandleW(nullptr), nullptr);
}

bool ClipEditor::controls() {
    for (auto [id, zh, en] : {std::tuple{Undo, L"撤销", L"Undo"}, {Redo, L"重做", L"Redo"},
            {Split, L"分割", L"Split"}, {Delete, L"删除片段", L"Delete clip"},
            {Crop, L"裁剪画面…", L"Crop video…"}, {Snapshot, L"取帧…", L"Snapshot…"}}) {
        if (!make_control(id, L"BUTTON", prefs_.label(zh, en), WS_TABSTOP | BS_PUSHBUTTON)) return false;
    }
    if (!output_controls()) return false;
    const auto slider = [&](Control id, Control label, const wchar_t* caption) {
        if (!make_control(label, L"STATIC", caption, SS_CENTERIMAGE | SS_NOPREFIX) ||
            !make_control(id, TRACKBAR_CLASSW, caption, WS_TABSTOP | TBS_NOTICKS | TBS_TRANSPARENTBKGND)) return false;
        SendMessageW(controls_[id], TBM_SETRANGE, FALSE, MAKELPARAM(0, slider_steps));
        SendMessageW(controls_[id], TBM_SETLINESIZE, 0, 20);
        SendMessageW(controls_[id], TBM_SETPAGESIZE, 0, 500);
        return true;
    };
    if (!slider(Start, StartLabel, prefs_.label(L"开始", L"Start")) ||
        !slider(End, EndLabel, prefs_.label(L"结束", L"End")) ||
        !slider(Seek, SeekLabel, prefs_.label(L"播放位置", L"Playhead"))) return false;
    for (auto [id, zh, en] : {std::tuple{Play, L"播放", L"Play"},
            {StepBack, L"后退一步", L"Step back"}, {StepForward, L"前进一步", L"Step forward"},
            {Reset, L"还原", L"Reset"}, {Save, L"保存…", L"Save…"}, {CopyClip, L"复制剪辑版", L"Copy edited clip"}}) {
        if (!make_control(id, L"BUTTON", prefs_.label(zh, en), WS_TABSTOP | BS_PUSHBUTTON)) return false;
    }
    if (!make_control(Status, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS)) return false;
    for (auto [id, caption] : {std::pair{CropFree, prefs_.label(L"自由", L"Free")}, {CropWide, L"16:9"},
            {CropStandard, L"4:3"}, {CropSquare, L"1:1"}}) {
        const DWORD group = id == CropFree ? WS_GROUP | WS_TABSTOP : 0;
        if (!make_control(id, L"BUTTON", caption, group | BS_AUTORADIOBUTTON | BS_PUSHLIKE)) return false;
    }
    for (auto [id, zh, en] : {std::tuple{CropReset, L"全画面", L"Full frame"}, {CropCancel, L"取消", L"Cancel"},
            {CropApply, L"确定裁剪", L"Apply"}}) {
        const DWORD group = id == CropReset ? WS_GROUP : 0;
        if (!make_control(id, L"BUTTON", prefs_.label(zh, en), group | WS_TABSTOP | BS_PUSHBUTTON)) return false;
    }
    show_crop_controls();
    sync_output_controls();
    return true;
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
    const auto export_top = timeline_.top - s(34);
    const auto tool_top = cropping_ ? export_top : export_top - s(31);
    layout_output_controls(export_top, edge);
    place(viewport_, {edge, edge, width - edge, tool_top - s(8)});
    const auto toolbar = [&](std::initializer_list<std::pair<Control, int>> items) {
        int offset = 0;
        for (auto [id, span] : items) {
            place(controls_[id], {edge + s(offset), tool_top, edge + s(offset + span), tool_top + s(26)});
            offset += span + 5;
        }
    };
    toolbar({{Undo, 56}, {Redo, 56}, {Split, 60}, {Delete, 82}, {Crop, 96}, {Snapshot, 88}});
    toolbar({{CropFree, 48}, {CropWide, 46}, {CropStandard, 44}, {CropSquare, 42}, {CropReset, 80},
             {CropCancel, 64}, {CropApply, 72}});
    const int divider = width / 2;
    place(controls_[StartLabel], {edge, timeline_.bottom + s(2), edge + s(48), timeline_.bottom + s(24)});
    place(controls_[Start], {edge + s(52), timeline_.bottom + s(1), divider - s(10), timeline_.bottom + s(25)});
    place(controls_[EndLabel], {divider, timeline_.bottom + s(2), divider + s(48), timeline_.bottom + s(24)});
    place(controls_[End], {divider + s(52), timeline_.bottom + s(1), width - edge, timeline_.bottom + s(25)});
    place(controls_[SeekLabel], {edge, timeline_.bottom + s(26), edge + s(66), timeline_.bottom + s(46)});
    place(controls_[Seek], {edge + s(68), timeline_.bottom + s(24), width - edge, timeline_.bottom + s(49)});
    place(controls_[Status], {edge, footer - s(19), width - edge, footer});
    int offset = 0;
    for (auto [id, span] : {std::pair{Play, 66}, {StepBack, 86}, {StepForward, 86}, {Reset, 60}}) {
        place(controls_[id], {edge + s(offset), footer, edge + s(offset + span), footer + s(29)});
        offset += span + 5;
    }
    const bool compact = width < s(560);
    const int copy_width = compact ? 106 : 124, save_width = compact ? 64 : 84;
    const int copy_left = width - edge - s(copy_width);
    place(controls_[Save], {copy_left - s(6 + save_width), footer, copy_left - s(6), footer + s(29)});
    place(controls_[CopyClip], {copy_left, footer, width - edge, footer + s(29)});
    resize_preview();
    InvalidateRect(window_, nullptr, FALSE);
    InvalidateRect(viewport_, nullptr, FALSE);
}

void ClipEditor::paint_timeline(Painter& pen) {
    if (timeline_.empty()) return;
    const float scale = dpi_ / 96.0f;
    const float cr = 7.0f * scale;
    const D2D1_COLOR_F track_bg = theme_.contrast ? theme_.card_bg : (theme_.dark ? color(0xff0b0d11) : color(0xffe5eaf2));
    pen.round(timeline_, cr, track_bg);
    pen.round_border(timeline_, cr, theme_.border_hairline, std::max(1.0f, 1.0f * scale));
    if (!ready_) return;
    const auto& ranges = edit_timeline_.ranges();
    const auto source_duration = edit_timeline_.source_duration();
    for (size_t i = 0; i < filmstrip_.size(); ++i) {
        if (!filmstrip_[i] && previews_.thumbnails[i]) filmstrip_[i] = make_bitmap(pen.target(), *previews_.thumbnails[i]);
    }
    int64_t offset = 0;
    for (size_t clip = 0; clip < ranges.size(); ++clip) {
        const auto range = ranges[clip];
        for (size_t i = 0; i < filmstrip_.size(); ++i) {
            if (!filmstrip_[i]) continue;
            const auto tile_start = static_cast<int64_t>(static_cast<long double>(source_duration) * i / filmstrip_.size());
            const auto tile_end = i + 1 == filmstrip_.size() ? source_duration
                : static_cast<int64_t>(static_cast<long double>(source_duration) * (i + 1) / filmstrip_.size());
            const auto left = std::max(tile_start, range.start), right = std::min(tile_end, range.end);
            if (left >= right) continue;
            const Rect slice{frame_x(offset + left - range.start), timeline_.top + dip(2, dpi_),
                             frame_x(offset + right - range.start), timeline_.bottom - dip(2, dpi_)};
            if (slice.empty()) continue;
            const auto size = filmstrip_[i]->GetPixelSize();
            const float bw = static_cast<float>(size.width), bh = static_cast<float>(size.height);
            const float sw = static_cast<float>(slice.width()), sh = static_cast<float>(slice.height());
            // Center-crop each thumbnail to fill its slice continuously without black gaps.
            D2D1_RECT_F src = D2D1::RectF(0.0f, 0.0f, bw, bh);
            if (bw > 0.0f && bh > 0.0f && sw > 0.0f && sh > 0.0f) {
                const float tile_aspect = sw / sh;
                const float bmp_aspect = bw / bh;
                if (bmp_aspect > tile_aspect) {
                    const float keep_w = bh * tile_aspect;
                    const float margin = (bw - keep_w) * 0.5f;
                    src = D2D1::RectF(margin, 0.0f, bw - margin, bh);
                } else {
                    const float keep_h = bw / tile_aspect;
                    const float margin = (bh - keep_h) * 0.5f;
                    src = D2D1::RectF(0.0f, margin, bw, bh - margin);
                }
            }
            const auto dest = box(slice);
            pen.target().DrawBitmap(filmstrip_[i].Get(), &dest, clip == selected_ ? 1.0f : 0.56f,
                                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
        }
        if (clip > 0) {
            const auto x = frame_x(offset);
            pen.line({x, timeline_.top}, {x, timeline_.bottom}, theme_.border_strong, static_cast<float>(dip(2, dpi_)));
        }
        offset += range.duration();
    }
    const auto selected = edit_timeline_.edited_range(selected_);
    const auto start = frame_x(selected.start), end = frame_x(selected.end);
    const auto r = std::max(3, dip(5, dpi_));
    pen.round_border({start, timeline_.top, end, timeline_.bottom}, 5.0f * scale, theme_.accent, std::max(2.0f, 2.0f * scale));
    for (auto x : {start, end}) {
        pen.round({x - r, timeline_.top, x + r, timeline_.bottom}, 4.5f * scale, theme_.accent);
        pen.line({x, timeline_.top + dip(9, dpi_)}, {x, timeline_.bottom - dip(9, dpi_)}, theme_.on_accent, std::max(1.2f, 1.3f * scale));
    }
    const int x = frame_x(playhead_);
    pen.line({x, timeline_.top - dip(3, dpi_)}, {x, timeline_.bottom + dip(3, dpi_)}, theme_.ink_primary, std::max(2.0f, 2.0f * scale));
    pen.circle({x, timeline_.top - dip(3, dpi_)}, 3.5f * scale, theme_.accent);
}

void ClipEditor::paint() {
    if (!surface_.open(graphics_, window_, {}, false)) return;
    Painter pen(*surface_.target.Get(), graphics_);
    const float scale = dpi_ / 96.0f;
    pen.target().BeginDraw();
    pen.target().Clear(theme_.canvas_bg);
    if (!timeline_.empty() && !theme_.contrast) {
        const auto size = pen.target().GetPixelSize();
        const int edge = dip(10, dpi_);
        const int footer_line_y = static_cast<int>(size.height) - dip(47, dpi_);
        if (footer_line_y > timeline_.bottom) {
            pen.line({edge, footer_line_y}, {static_cast<int>(size.width) - edge, footer_line_y}, theme_.divider, 1.0f * scale);
        }
    }
    paint_timeline(pen);
    if (FAILED(pen.target().EndDraw())) {
        for (auto& tile : filmstrip_) tile.Reset();
        surface_.reset();
    }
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
        edit_timeline_ = ClipTimeline(previews_.info->duration);
        if (format_ == RecordingFormat::Gif) can_play_ = SUCCEEDED(previews_.status);
        resize_preview();
        if (format_ == RecordingFormat::Mp4 && !playback_) preview_worker_.request(0);
        sync_output_controls();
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
    EnableWindow(controls_[Play], can_play_ && ready_ && !busy_ && !cropping_);
    EnableWindow(controls_[Seek], ready_ && !busy_);
    for (auto id : {Start, End, Reset, StepBack, StepForward}) EnableWindow(controls_[id], ready_ && !busy_ && !cropping_);
    EnableWindow(controls_[Save], (ready_ || preview_error_) && !busy_ && !cropping_);
    EnableWindow(controls_[CopyClip], (ready_ || preview_error_) && !busy_ && !cropping_);
    EnableWindow(controls_[Undo], !undo_.empty() && !busy_);
    EnableWindow(controls_[Redo], !redo_.empty() && !busy_);
    EnableWindow(controls_[Split], edit_timeline_.can_split(playhead_) && !busy_);
    EnableWindow(controls_[Delete], edit_timeline_.ranges().size() > 1 && !busy_);
    for (auto id : {Crop, Snapshot}) EnableWindow(controls_[id], ready_ && !busy_);
    SetWindowTextW(controls_[Crop], export_options_.crop ? prefs_.label(L"编辑裁剪…", L"Edit crop…") : prefs_.label(L"裁剪画面…", L"Crop video…"));
    SetWindowTextW(controls_[Play], playing_ ? prefs_.label(L"暂停", L"Pause") : prefs_.label(L"播放", L"Play"));
    SendMessageW(controls_[Seek], TBM_SETPOS, TRUE, slider_position(playhead_, edit_timeline_.duration()));
    if (ready_) {
        const auto selected = edit_timeline_.ranges()[selected_];
        const auto source = edit_timeline_.source_duration();
        SendMessageW(controls_[Start], TBM_SETPOS, TRUE, slider_position(selected.start, source));
        SendMessageW(controls_[End], TBM_SETPOS, TRUE, slider_position(selected.end, source));
    }
    std::wstring status;
    if (frame_action_) status = prefs_.label(L"正在读取当前帧…", L"Reading the current frame…");
    else if (busy_) status = prefs_.label(L"正在导出…", L"Exporting…");
    else if (preview_error_ && !ready_) status = prefs_.label(L"预览不可用，可以保存原始录屏。", L"Preview unavailable. You can save the original.");
    else if (!ready_) status = prefs_.label(L"正在读取录屏…", L"Loading recording…");
    else {
        const auto selected = edit_timeline_.ranges()[selected_];
        const auto output_duration = clip_output_time(edit_timeline_.duration(), export_options_.speed);
        status = time_label(selected.start) + L"  →  " + time_label(selected.end) +
            prefs_.label(L"  ·  输出 ", L"  ·  Output ") + time_label(output_duration);
        if (format_ == RecordingFormat::Mp4 && output_gif() && output_duration > max_mp4_to_gif_duration)
            status += prefs_.label(L"  ·  转 GIF 需 ≤ 60 秒", L"  ·  GIF max 60s");
        else if (feedback_) { status += L"  ·  "; status += feedback_; }
        else if (preview_error_) status += prefs_.label(L"  ·  播放不可用", L"  ·  Playback unavailable");
    }
    if (cropping_) update_crop_status();
    else SetWindowTextW(controls_[Status], status.c_str());
    InvalidateRect(window_, nullptr, FALSE);
}

int ClipEditor::slider_position(int64_t time, int64_t duration) const {
    if (duration <= 0) return 0;
    return static_cast<int>(std::clamp(static_cast<double>(time) / duration * slider_steps, 0.0,
                                       static_cast<double>(slider_steps)) + 0.5);
}

int64_t ClipEditor::slider_time(HWND control) const {
    const auto position = SendMessageW(control, TBM_GETPOS, 0, 0);
    const auto duration = control == controls_[Seek] ? edit_timeline_.duration() : edit_timeline_.source_duration();
    return static_cast<int64_t>(static_cast<double>(position) * duration / slider_steps + 0.5);
}

int64_t ClipEditor::at_x(int x) const {
    if (!ready_ || timeline_.empty()) return 0;
    const auto offset = std::clamp(x, timeline_.left, timeline_.right) - timeline_.left;
    return static_cast<int64_t>(static_cast<double>(offset) * edit_timeline_.duration() / timeline_.width() + 0.5);
}

int ClipEditor::frame_x(int64_t time) const {
    return ready_ ? timeline_.left + static_cast<int>(static_cast<double>(time) * timeline_.width() / edit_timeline_.duration() + 0.5)
                  : timeline_.left;
}

void ClipEditor::change_range(Drag part, int64_t time) {
    if (!ready_ || busy_) return;
    pause();
    if (part == Drag::Playhead) { seek(time); return; }
    const bool start = part == Drag::Start;
    edit_timeline_.trim(selected_, start, time);
    const auto clip = edit_timeline_.edited_range(selected_);
    seek(start ? clip.start : clip.end, selected_);
}

void ClipEditor::move_drag(int x) {
    if (drag_ == Drag::Playhead) { change_range(drag_, at_x(x)); return; }
    if (drag_ == Drag::None || timeline_.empty()) return;
    const auto delta = static_cast<long double>(x - drag_x_) * drag_duration_ / timeline_.width();
    const auto time = std::clamp(drag_value_ + delta, 0.0L, static_cast<long double>(edit_timeline_.source_duration()));
    change_range(drag_, static_cast<int64_t>(time));
}

ClipEditor::EditPoint ClipEditor::edit_point() const { return {edit_timeline_, export_options_, playhead_, selected_}; }

void ClipEditor::remember(EditPoint prior) {
    if (prior.timeline == edit_timeline_ && prior.output == export_options_) return;
    if (undo_.size() == edit_history_limit) undo_.erase(undo_.begin());
    undo_.push_back(std::move(prior));
    redo_.clear();
    update();
}

void ClipEditor::commit_gesture() {
    if (!before_gesture_) return;
    auto prior = std::exchange(before_gesture_, std::nullopt);
    remember(std::move(*prior));
}

void ClipEditor::edit_segments(Control command) {
    if (busy_ || !ready_ || cropping_) return;
    commit_gesture();
    pause();
    auto prior = edit_point();
    if (command == Undo || command == Redo) {
        auto& from = command == Undo ? undo_ : redo_;
        auto& to = command == Undo ? redo_ : undo_;
        if (from.empty()) return;
        to.push_back(std::move(prior));
        auto restored = std::move(from.back());
        from.pop_back();
        edit_timeline_ = std::move(restored.timeline);
        export_options_ = restored.output;
        sync_output_controls();
        resize_preview();
        selected_ = restored.selected;
        seek(restored.playhead, edit_timeline_.position(restored.playhead).index);
        return;
    }
    if (command == Split) {
        if (!edit_timeline_.split(playhead_)) return;
        seek(playhead_);
    } else if (command == Delete) {
        const auto removed = edit_timeline_.edited_range(selected_);
        if (!edit_timeline_.erase(selected_)) return;
        seek(removed.start);
    } else if (command == Reset) {
        edit_timeline_ = ClipTimeline(edit_timeline_.source_duration());
        export_options_ = {};
        sync_output_controls();
        resize_preview();
        seek(0);
    }
    remember(std::move(prior));
}

void ClipEditor::step_playhead(bool forward, bool one_second) {
    if (!ready_ || busy_ || closing_ || cropping_ || drag_ != Drag::None) return;
    pause();
    std::span<const int64_t> frame_times;
    if (previews_.gif_frame_times) frame_times = *previews_.gif_frame_times;
    seek(edit_timeline_.step(playhead_, forward, one_second, export_options_.speed, frame_times));
}

void ClipEditor::seek(int64_t time, std::optional<size_t> segment) {
    if (!ready_) return;
    feedback_ = nullptr;
    playhead_ = std::clamp(time, int64_t{0}, edit_timeline_.duration());
    const auto position = edit_timeline_.position(playhead_);
    preview_segment_ = segment.value_or(position.index);
    if (!segment) selected_ = position.index;
    const auto source = preview_source_time();
    if (playback_) {
        pending_seek_ = active_seek_ == source ? std::nullopt : std::optional{source};
        send_pending_seek();
    }
    if (format_ == RecordingFormat::Gif || cropping_ || !playback_) preview_worker_.request(source);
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
    if (ready_) preview_worker_.request(preview_source_time());
    resize_preview();
    update();
}

void ClipEditor::play_pause() {
    if (playing_) { pause(); return; }
    if (!ready_ || !can_play_ || busy_ || cropping_) return;
    if (playhead_ >= edit_timeline_.duration() - 1) seek(0);
    else if (preview_segment_ != edit_timeline_.position(playhead_).index) seek(playhead_);
    if (!can_play_) return;
    // Play after the last asynchronous seek completes. An old position at
    // the trim end must not stop a new playback before its first frame.
    if (playback_ && !active_seek_) {
        if (!apply_playback_speed()) return;
        if (!playback_->play()) { playback_failed(); return; }
    }
    feedback_ = nullptr;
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
    const auto& ranges = edit_timeline_.ranges();
    const auto duration = edit_timeline_.duration();
    if (playback_) {
        const auto source = playback_->position();
        while (source >= ranges[preview_segment_].end) {
            const auto next = preview_segment_ + 1;
            if (next == ranges.size()) { pause(); seek(duration); return; }
            if (ranges[next].start != ranges[preview_segment_].end) {
                playback_->pause();
                seek(edit_timeline_.edited_range(next).start, next);
                if (playback_ && !active_seek_ && apply_playback_speed() && !playback_->play()) playback_failed();
                return;
            }
            preview_segment_ = next;
        }
        const auto clip = edit_timeline_.edited_range(preview_segment_);
        playhead_ = clip.start + std::max<int64_t>(0, source - ranges[preview_segment_].start);
    } else {
        const auto elapsed = static_cast<int64_t>(GetTickCount64() - playback_tick_) * (media_second / 1000);
        const auto advanced = clip_source_time(elapsed, export_options_.speed);
        if (advanced >= duration - playback_start_) {
            if (format_ == RecordingFormat::Gif && duration > 0) {
                // Loop GIF preview smoothly (matching MSnip's clip editor playback).
                playback_start_ = 0;
                playback_tick_ = GetTickCount64();
                playhead_ = 0;
                const auto position = edit_timeline_.position(0);
                preview_segment_ = position.index;
                preview_worker_.request(position.source);
            } else {
                pause();
                seek(duration);
                return;
            }
        } else {
            playhead_ = playback_start_ + advanced;
            const auto position = edit_timeline_.position(playhead_);
            preview_segment_ = position.index;
            preview_worker_.request(position.source);
        }
    }
    EnableWindow(controls_[Split], edit_timeline_.can_split(playhead_));
    SendMessageW(controls_[Seek], TBM_SETPOS, TRUE, slider_position(playhead_, duration));
    const auto area = native(timeline_.inflated(dip(6, dpi_)));
    InvalidateRect(window_, &area, FALSE);
}

void ClipEditor::save(bool clipboard) {
    if ((!ready_ && !preview_error_) || busy_ || closing_ || cropping_) return;
    pause();
    HRESULT result{};
    const bool gif = output_gif();
    if (format_ == RecordingFormat::Mp4 && gif && ready_ &&
        clip_output_time(edit_timeline_.duration(), export_options_.speed) > max_mp4_to_gif_duration) {
        MessageBoxW(window_, prefs_.label(L"转为 GIF 最长支持 60 秒，请先裁剪或加速。",
                                          L"GIF export supports up to 60 seconds. Trim or speed up the clip first."),
                    L"WSnip", MB_ICONINFORMATION | MB_OK);
        return;
    }
    auto destination = clipboard ? recording_channel::media_path(staging_, true, gif)
        : choose_recording_destination(window_, prefs_.folder, gif, prefs_.chinese(), result);
    if (destination.empty()) {
        if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) show_save_error(FAILED(result) ? result : E_FAIL);
        return;
    }
    auto ranges = ready_ ? edit_timeline_.ranges() : std::vector{ClipRange{0, 1}};
    const auto duration = ready_ ? edit_timeline_.source_duration() : 1;
    auto source = source_;
    if (clipboard) clipboard_output_ = destination;
    else file_output_ = destination;
    busy_ = true;
    sync_output_controls();
    update();
    try {
        worker_ = std::jthread([window = window_, source = std::move(source), destination = std::move(destination),
                                 ranges = std::move(ranges), duration, format = format_, options = export_options_](std::stop_token stop) {
            HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(status)) {
                try { status = export_clip(source, destination, format, ranges, duration, stop, options); }
                catch (const std::bad_alloc&) { status = E_OUTOFMEMORY; }
                catch (...) { status = E_FAIL; }
                CoUninitialize();
            }
            PostMessageW(window, export_done, static_cast<WPARAM>(status), 0);
        });
    } catch (...) { export_complete(E_FAIL); }
}

void ClipEditor::export_complete(HRESULT result) {
    if (worker_.joinable()) worker_.join();
    busy_ = false;
    sync_output_controls();
    if (!clipboard_output_.empty()) {
        if (SUCCEEDED(result) && !close_after_work_) result = copied_ ? copied_(clipboard_output_) : E_UNEXPECTED;
        if (FAILED(result) || close_after_work_) DeleteFileW(clipboard_output_.c_str());
        clipboard_output_.clear();
    }
    const auto exported = std::exchange(file_output_, {});
    if (result == S_OK && !exported.empty() && saved_) saved_(exported);
    if (SUCCEEDED(result) || close_after_work_) { close(); return; }
    update();
    show_save_error(result);
}

void ClipEditor::show_save_error(HRESULT result) {
    if (result == gif_duration_limit_exceeded) {
        MessageBoxW(window_, prefs_.label(L"转为 GIF 最长支持 60 秒，请先裁剪或加速。",
                                          L"GIF export supports up to 60 seconds. Trim or speed up the clip first."),
                    L"WSnip", MB_ICONINFORMATION | MB_OK);
        return;
    }
    wchar_t code[24]{};
    swprintf_s(code, L" (0x%08lX)", static_cast<unsigned long>(result));
    const auto text = std::wstring(prefs_.label(L"无法导出录屏。", L"Couldn't export the recording.")) + code;
    MessageBoxW(window_, text.c_str(), L"WSnip", MB_ICONWARNING | MB_OK);
}

void ClipEditor::close() {
    if (closing_) return;
    if (busy_) {
        close_after_work_ = true;
        worker_.request_stop();
        return;
    }
    closing_ = true;
    pause();
    ShowWindow(window_, SW_HIDE);
    PostMessageW(host_, clip_editor_done, 0, reinterpret_cast<LPARAM>(window_));
}

bool ClipEditor::route(MSG& message) {
    if (closing_ || !window_ || (message.hwnd != window_ && !IsChild(window_, message.hwnd))) return false;
    if ((message.hwnd == controls_[OutputFormat] || message.hwnd == controls_[GifQuality] || message.hwnd == controls_[Speed]) &&
        SendMessageW(message.hwnd, CB_GETDROPPEDSTATE, 0, 0)) return false;
    if (cropping_) return crop_keys(message) || IsDialogMessageW(window_, &message) != FALSE;
    if (message.message == WM_KEYDOWN) {
        const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool repeat = (message.lParam & (1L << 30)) != 0;
        if (!control && GetKeyState(VK_MENU) >= 0 && (message.wParam == VK_LEFT || message.wParam == VK_RIGHT) &&
            message.hwnd != controls_[Start] && message.hwnd != controls_[End] && message.hwnd != controls_[OutputFormat] &&
            message.hwnd != controls_[GifQuality] && message.hwnd != controls_[Speed]) {
            step_playhead(message.wParam == VK_RIGHT, shift);
            return true;
        }
        if ((control && message.wParam == 'B') || (!control && GetKeyState(VK_MENU) >= 0 && message.wParam == 'S')) {
            if (!repeat) edit_segments(Split);
            return true;
        }
        if (control && message.wParam == 'Z') { edit_segments(shift ? Redo : Undo); return true; }
        if (control && message.wParam == 'Y') { edit_segments(Redo); return true; }
        if ((message.wParam == VK_DELETE || message.wParam == VK_BACK) && !control) { if (!repeat) edit_segments(Delete); return true; }
        if (message.wParam == VK_ESCAPE) { close(); return true; }
        if (control && message.wParam == 'S') { save(); return true; }
        if (control && shift && message.wParam == 'C') { if (!repeat) save(true); return true; }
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
    if (hwnd == viewport_) return viewport_message(msg, wp, lp);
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
        SetBkColor(dc, to_colorref(theme_.canvas_bg));
        SetTextColor(dc, to_colorref(theme_.ink_primary));
        return reinterpret_cast<LRESULT>(background_);
    }
    case WM_NOTIFY:
        if (lp && !theme_.contrast) {
            const auto& hdr = *reinterpret_cast<const NMHDR*>(lp);
            if (hdr.code == NM_CUSTOMDRAW) {
                const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
                if (hdr.hwndFrom == controls_[Start] || hdr.hwndFrom == controls_[End] || hdr.hwndFrom == controls_[Seek]) {
                    const auto res = draw_themed_trackbar_cd(draw, theme_, dpi_, theme_.canvas_bg, &ui_painter_);
                    if (res != CDRF_DODEFAULT) return res;
                } else if (draw.dwDrawStage == CDDS_PREPAINT) {
                    const auto cid = static_cast<Control>(hdr.idFrom - button_base);
                    const bool primary = cid == CopyClip || cid == CropApply;
                    UiGlyph glyph = UiGlyph::None;
                    switch (cid) {
                    case Play: glyph = playing_ ? UiGlyph::Pause : UiGlyph::Play; break;
                    case StepBack: glyph = UiGlyph::StepBack; break;
                    case StepForward: glyph = UiGlyph::StepForward; break;
                    case Undo: glyph = UiGlyph::Undo; break;
                    case Redo: glyph = UiGlyph::Redo; break;
                    case Split: glyph = UiGlyph::Split; break;
                    case Delete: glyph = UiGlyph::Trash; break;
                    case Crop: glyph = UiGlyph::Crop; break;
                    case Snapshot: glyph = UiGlyph::Camera; break;
                    case Mute: glyph = export_options_.mute_audio ? UiGlyph::VolumeOff : UiGlyph::VolumeOn; break;
                    case Reset: case CropReset: glyph = UiGlyph::Reset; break;
                    case Save: glyph = UiGlyph::Save; break;
                    case CopyClip: glyph = UiGlyph::Copy; break;
                    case CropApply: glyph = UiGlyph::Check; break;
                    default: break;
                    }
                    if (draw_themed_button_cd(draw, font_, theme_, dpi_, theme_.canvas_bg, primary, false, glyph, &ui_painter_))
                        return CDRF_SKIPDEFAULT;
                }
            }
        }
        break;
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
        if (!ready_ || busy_) return 0;
        const auto control = reinterpret_cast<HWND>(lp);
        const auto action = LOWORD(wp);
        if (action == TB_ENDTRACK) { commit_gesture(); return 0; }
        if (control == controls_[Seek]) { change_range(Drag::Playhead, slider_time(control)); return 0; }
        if (cropping_) return 0;
        if (control != controls_[Start] && control != controls_[End]) return 0;
        if (!before_gesture_) before_gesture_ = edit_point();
        change_range(control == controls_[Start] ? Drag::Start : Drag::End, slider_time(control));
        if (action != TB_THUMBTRACK && action != TB_THUMBPOSITION) commit_gesture();
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const Point cursor{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!ready_ || busy_ || !timeline_.inflated(dip(5, dpi_)).contains(cursor)) break;
        commit_gesture();
        pause();
        const auto selected = edit_timeline_.edited_range(selected_);
        const auto left = std::abs(cursor.x - frame_x(selected.start)), right = std::abs(cursor.x - frame_x(selected.end));
        const auto radius = dip(8, dpi_);
        if (!cropping_ && std::min(left, right) <= radius) {
            drag_ = left <= right ? Drag::Start : Drag::End;
            before_gesture_ = edit_point();
            drag_x_ = cursor.x;
            drag_duration_ = edit_timeline_.duration();
            const auto clip = edit_timeline_.ranges()[selected_];
            drag_value_ = drag_ == Drag::Start ? clip.start : clip.end;
        } else drag_ = Drag::Playhead;
        SetCapture(window_);
        move_drag(cursor.x);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (drag_ != Drag::None && GetCapture() == window_) move_drag(GET_X_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        if (drag_ != Drag::None) { move_drag(GET_X_LPARAM(lp)); ReleaseCapture(); }
        return 0;
    case WM_CAPTURECHANGED:
        drag_ = Drag::None;
        commit_gesture();
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) == CBN_SELCHANGE) {
            const auto id = static_cast<Control>(LOWORD(wp) - button_base);
            if (id == OutputFormat || id == GifQuality || id == Speed) change_output(id);
            return 0;
        }
        if (HIWORD(wp) != BN_CLICKED) break;
        switch (LOWORD(wp) - button_base) {
        case Play: play_pause(); return 0;
        case StepBack: case StepForward: step_playhead(LOWORD(wp) - button_base == StepForward, GetKeyState(VK_SHIFT) < 0); return 0;
        case Mute: change_output(Mute); return 0;
        case Undo: case Redo: case Split: case Delete: case Reset:
            edit_segments(static_cast<Control>(LOWORD(wp) - button_base));
            return 0;
        case Snapshot: snapshot_menu(); return 0;
        case Crop: case CropFree: case CropWide: case CropStandard: case CropSquare: case CropReset: case CropCancel: case CropApply:
            crop_action(static_cast<Control>(LOWORD(wp) - button_base));
            return 0;
        case Save: save(); return 0;
        case CopyClip: save(true); return 0;
        }
        break;
    case clip_playback_event:
        if (!playback_) return 0;
        if (wp == MF_MEDIA_ENGINE_EVENT_CANPLAY) {
            if (!can_play_) {
                can_play_ = true;
                sync_output_controls();
            }
            send_pending_seek();
            resize_preview();
            update();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_SEEKED && active_seek_) {
            active_seek_.reset();
            send_pending_seek();
            if (playing_ && !active_seek_ && playback_ && apply_playback_speed() && !playback_->play()) playback_failed();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_ENDED && playing_ && !active_seek_) {
            pause();
            playhead_ = edit_timeline_.duration();
            update();
        } else if (wp == MF_MEDIA_ENGINE_EVENT_ERROR) {
            playback_failed();
        }
        return 0;
    case clip_previews_ready: previews_ready(); return 0;
    case WM_TIMER: if (wp == playback_timer) tick(); return 0;
    case export_done: export_complete(static_cast<HRESULT>(wp)); return 0;
    case snapshot_done: snapshot_complete(static_cast<HRESULT>(wp)); return 0;
    case WM_CLOSE: close(); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace wsnip::win
