#include "win/recording_session.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <stdexcept>

namespace wsnip::win {
namespace {

void fallback(HDC dc, RECT area, HFONT font, const UiTheme& theme, const wchar_t* text, bool selected, bool focused) {
    const int saved = SaveDC(dc);
    SetDCBrushColor(dc, to_colorref(selected ? theme.accent : theme.opaque_bar()));
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (font) SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, to_colorref(selected ? theme.on_accent : theme.ink_primary));
    DrawTextW(dc, text, -1, &area, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (focused) DrawFocusRect(dc, &area);
    if (saved) RestoreDC(dc, saved);
}

void fit_text(Painter& pen, Rect area, std::wstring_view value, float size, D2D1_COLOR_F ink, bool semibold) {
    const int width = pen.measure(value, size, semibold).x;
    if (width > area.width()) size *= static_cast<float>(area.width()) / width;
    pen.centered(area, value, size, ink, semibold);
}

} // namespace

void RecordingSession::layout_controls() {
    const bool setup = configuring();
    const bool adjusting = stage_ == Stage::Adjust;
    const bool countdown = stage_ == Stage::Countdown;
    const bool starting = stage_ == Stage::Starting;
    const bool running = is_recording();
    const bool paused = stage_ == Stage::Paused;
    const bool drawing = running && ink_ && ink_->drawing();
    const auto scale = [this](int value) { return dip(value, dpi_); };
    if (!adjusting) {
        // Keep every state inside the full panel's protected area. Above a selection the bottom edge stays put.
        auto bounds = recording_controls_bounds(region_, source_work_, dpi_);
        if (countdown || (!setup && !running)) bounds.left = bounds.right - scale(countdown ? 325 : 224);
        if (!setup && !drawing) {
            if (bounds.bottom <= region_.top) bounds.top = bounds.bottom - scale(44);
            else bounds.bottom = bounds.top + scale(44);
        }
        if (!position_panel(bounds)) throw std::runtime_error("Resize recording controls");
    }
    if (tips_) SendMessageW(tips_, TTM_POP, 0, 0);
    const auto place = [&](HWND child, Rect r, const wchar_t* text, bool visible) {
        if (text) SetWindowTextW(child, text);
        if (visible) {
            SetWindowPos(child, nullptr, scale(r.left), scale(r.top), scale(r.right) - scale(r.left), scale(r.bottom) - scale(r.top),
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(child, nullptr, FALSE);
        }
        ShowWindow(child, visible ? SW_SHOWNA : SW_HIDE);
    };
    const int y = drawing ? 64 : 7;
    const auto slot = [y](int x, int width = 30) { return Rect{x, y, x + width, y + 30}; };
    const auto start = countdown ? prefs_.label(L"立即录制", L"Start now") :
                       paused ? prefs_.label(L"继续", L"Resume") :
                       running ? prefs_.label(L"暂停", L"Pause") : prefs_.label(L"录制", L"Record");
    place(buttons_[AdjustArea], setup ? Rect{167, 58, 257, 87} : slot(154),
          adjusting ? prefs_.label(L"完成微调", L"Done adjusting") : prefs_.label(L"微调范围", L"Adjust area"), setup || countdown);
    place(hud_[0], slot(128), nullptr, running);
    place(hud_[1], slot(161), nullptr, running);
    place(buttons_[Draw], slot(194), drawing ? prefs_.label(L"退出标注", L"Exit drawing") : prefs_.label(L"实时标注", L"Draw"), running);
    place(buttons_[StartPause], setup ? Rect{263, 58, 341, 87} : countdown ? slot(188, 94) : slot(227),
          start, setup || countdown || running);
    place(buttons_[Trim], slot(260), prefs_.label(L"裁剪…", L"Trim…"), running);
    place(buttons_[Finish], slot(293), prefs_.label(L"保存", L"Save"), running);
    place(buttons_[Cancel], setup ? Rect{352, 58, 421, 87} : slot(countdown ? 288 : running ? 326 : 187),
          prefs_.label(L"取消", L"Cancel"), setup || countdown || running || starting);
    place(buttons_[Copy], slot(359, 66), prefs_.label(L"复制", L"Copy"), running);
    const auto status = setup ? Rect{10, 58, 162, 87} : countdown ? Rect{8, 5, 147, 39} :
                        running ? Rect{6, y - 2, 122, y + 32} : Rect{8, 5, starting ? 182 : 216, 39};
    place(status_label_, status, nullptr, true);
    ShowWindow(adjust_hint_, adjusting ? SW_SHOWNA : SW_HIDE);
}

LRESULT CALLBACK RecordingSession::track_action(HWND control, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<RecordingSession*>(data);
    const bool hud = control == self.hud_[0] || control == self.hud_[1];
    if (msg == WM_MOUSEMOVE && control != self.hovered_) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, control, 0};
        if (TrackMouseEvent(&track)) {
            const auto previous = self.hovered_;
            self.hovered_ = control;
            if (previous) InvalidateRect(previous, nullptr, FALSE);
            InvalidateRect(control, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE || (msg == WM_SHOWWINDOW && !wp) || msg == WM_NCDESTROY) {
        if (control == self.hovered_) {
            self.hovered_ = nullptr;
            InvalidateRect(control, nullptr, FALSE);
        }
        if (msg == WM_NCDESTROY) RemoveWindowSubclass(control, track_action, id);
    }
    // Keep native checkbox state, Tab, Space and MSAA, including on classic controls without NM_CUSTOMDRAW.
    if (hud && (msg == WM_PAINT || msg == WM_PRINTCLIENT)) {
        PAINTSTRUCT paint{};
        HDC dc = msg == WM_PAINT ? BeginPaint(control, &paint) : reinterpret_cast<HDC>(wp);
        RECT area{};
        GetClientRect(control, &area);
        const auto state = SendMessageW(control, BM_GETSTATE, 0, 0);
        self.paint_recording_action(control, dc, area, (state & BST_PUSHED) != 0, GetFocus() == control);
        if (msg == WM_PAINT) EndPaint(control, &paint);
        return 0;
    }
    const auto result = DefSubclassProc(control, msg, wp, lp);
    if (hud && (msg == BM_SETCHECK || msg == BM_SETSTATE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
        InvalidateRect(control, nullptr, FALSE);
    return result;
}

void RecordingSession::install_tips() {
    tips_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, panel_, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (tips_ && !qa_capture_allowed() && !SetWindowDisplayAffinity(tips_, WDA_EXCLUDEFROMCAPTURE)) {
        // Never let help text enter the video on a system without capture exclusion.
        DestroyWindow(tips_);
        tips_ = nullptr;
    }
    if (tips_) {
        SendMessageW(tips_, TTM_SETMAXTIPWIDTH, 0, dip(320, dpi_));
        SendMessageW(tips_, TTM_SETDELAYTIME, TTDT_INITIAL, 350);
    }
    const auto add = [&](HWND control) {
        if (control != status_label_ &&
            !SetWindowSubclass(control, track_action, 2, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("Track recording control");
        if (!tips_) return;
        TOOLINFOW info{};
        info.cbSize = TTTOOLINFOW_V2_SIZE;
        info.hwnd = panel_;
        info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        info.uId = reinterpret_cast<UINT_PTR>(control);
        info.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    };
    for (auto child : buttons_) add(child);
    for (auto child : hud_) add(child);
    add(status_label_);
}

const wchar_t* RecordingSession::tooltip(HWND control) const {
    if (control == status_label_) return displayed_status_.c_str();
    if (control == hud_[0]) return SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED ? prefs_.label(L"关闭点击波纹", L"Hide click ripples") :
                                                prefs_.label(L"开启点击波纹", L"Show click ripples");
    if (control == hud_[1]) return SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED ? prefs_.label(L"关闭快捷键提示", L"Hide shortcut badges") :
                                               prefs_.label(L"开启快捷键提示", L"Show shortcut badges");
    if (control == buttons_[StartPause]) {
        if (stage_ == Stage::Paused) return prefs_.label(L"继续录制 · 空格", L"Resume · Space");
        if (is_recording()) return prefs_.label(L"暂停录制 · 空格", L"Pause · Space");
        return stage_ == Stage::Countdown ? prefs_.label(L"跳过倒计时 · Enter", L"Start now · Enter")
                                          : prefs_.label(L"开始倒计时 · Enter", L"Start countdown · Enter");
    }
    if (control == buttons_[Draw]) return ink_ && ink_->drawing() ? prefs_.label(L"退出实时标注", L"Exit drawing") :
                                                                  prefs_.label(L"打开实时标注", L"Draw on the recording");
    if (control == buttons_[AdjustArea]) return stage_ == Stage::Adjust ? prefs_.label(L"完成微调", L"Done adjusting")
                                                                        : prefs_.label(L"微调录屏范围", L"Adjust recording area");
    if (control == buttons_[Trim]) return prefs_.label(L"结束录制并剪辑", L"Finish and edit recording");
    if (control == buttons_[Finish]) return prefs_.label(
        L"结束并保存到默认目录 · Ctrl+S。按住 Shift 或 Alt 点击另存为 · Ctrl+Shift+S",
        L"Save to the default folder · Ctrl+S. Shift or Alt + click to Save As · Ctrl+Shift+S");
    if (control == buttons_[Copy]) return prefs_.label(L"结束并复制 · Ctrl+Shift+C", L"Finish and copy · Ctrl+Shift+C");
    if (control == buttons_[Cancel]) return prefs_.label(L"放弃录制 · Esc", L"Discard recording · Esc");
    return L"";
}

void RecordingSession::paint_recording_status(const DRAWITEMSTRUCT& item) const {
    const auto area = rect(item.rcItem);
    auto* target = bar_painter_.begin(item.hDC, item.rcItem, graphics_.d2d.Get());
    if (!target) {
        const auto value = is_recording() && source_text_.empty() ? clock_text_.c_str() : displayed_status_.c_str();
        fallback(item.hDC, item.rcItem, font_, theme_, value, false, false);
        return;
    }
    Painter pen(*target, graphics_);
    target->Clear(theme_.opaque_bar());
    const auto scale = [this](int value) { return dip(value, dpi_); };
    const float s = dpi_ / 96.0f;
    const bool countdown = stage_ == Stage::Countdown;
    const bool paused = stage_ == Stage::Paused;
    const auto danger = theme_.contrast ? theme_.ink_primary : theme_.danger;
    if (configuring()) {
        const bool failed = controls_need_space_ || format_save_failed_;
        const auto message = format_save_failed_ ? prefs_.label(L"录屏格式未能保存", L"Format not saved") : displayed_status_.c_str();
        fit_text(pen, area, message, 12 * s, failed ? danger : theme_.ink_primary, failed);
    } else if (!is_recording() && !countdown) {
        const bool warning = stage_ == Stage::Encoding && (low_disk_stop_ || gif_cap_reached_);
        fit_text(pen, area, displayed_status_, 12.5f * s, warning ? danger :
                 theme_.contrast ? theme_.ink_primary : theme_.accent, true);
    } else {
        const bool detail = !countdown && !source_text_.empty();
        const int y = detail ? scale(10) : area.height() / 2;
        const int icon_x = scale(countdown ? 15 : 10);
        const bool gif = options_.format == RecordingFormat::Gif;
        const int right = area.right - scale(countdown ? 10 : 7);
        const Rect badge{right - scale(gif ? 31 : 34), y - scale(9), right, y + scale(9)};
        const int left = scale(countdown ? 32 : 20);
        if (countdown) {
            auto fill = danger;
            fill.a = theme_.contrast ? 0.0f : 0.09f;
            pen.circle({icon_x, y}, 10 * s, fill);
            pen.ring({icon_x, y}, 10 * s, danger, s);
            pen.centered({icon_x - scale(9), y - scale(10), icon_x + scale(9), y + scale(10)},
                         clock_text_, 12.5f * s, danger, true);
        } else if (paused) {
            const auto ink = theme_.contrast ? theme_.ink_primary : theme_.warning;
            for (int x : {icon_x - scale(4), icon_x + scale(1)})
                pen.round({x, y - scale(4), x + scale(3), y + scale(4)}, s, ink);
        } else {
            auto halo = danger;
            halo.a = theme_.contrast ? 0.0f : 0.16f;
            pen.circle({icon_x, y}, 5.9f * s, halo);
            pen.circle({icon_x, y}, 3.7f * s, danger);
        }
        const auto title = countdown ? prefs_.label(L"即将录屏", L"Starting") : clock_text_.c_str();
        fit_text(pen, {left, y - scale(9), badge.left - scale(4), y + scale(9)}, title, 12.5f * s, theme_.ink_primary, true);
        pen.round(badge, 5 * s, theme_.control_bg);
        pen.round_border(badge, 5 * s, theme_.contrast ? theme_.ink_primary : theme_.border_strong, s);
        pen.centered(badge, gif ? L"GIF" : L"MP4", 10.5f * s, theme_.ink_secondary, true);
        const int divider = area.right - std::max(1, scale(1));
        pen.fill({divider, scale(7), area.right, area.bottom - scale(7)}, theme_.divider);
        if (detail) {
            const bool alert = audio_alert_ != RecordingAudio::None || drawing_failed_;
            fit_text(pen, {scale(1), scale(19), divider - scale(3), area.bottom},
                     source_text_, 11 * s, alert ? danger : theme_.ink_secondary, alert);
        }
    }
    bar_painter_.end();
}

void RecordingSession::paint_recording_action(HWND control, HDC dc, RECT area, bool pressed, bool focused) const {
    const bool hud = control == hud_[0] || control == hud_[1];
    const bool active = hud ? SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED :
                        control == buttons_[Draw] && ink_ && ink_->drawing();
    const bool countdown = stage_ == Stage::Countdown;
    const bool start = countdown && control == buttons_[StartPause];
    const bool copy = control == buttons_[Copy];
    const bool cancel = control == buttons_[Cancel];
    const bool hover = hovered_ == control;
    const bool selected = active || pressed;
    const bool primary = start || copy;
    const auto r = rect(area);
    const float s = dpi_ / 96.0f;
    const Point center{r.width() / 2, r.height() / 2};
    const auto ink = primary || (selected && theme_.contrast) ? theme_.on_accent : selected ? theme_.accent :
                     cancel && is_recording() && !theme_.contrast ? theme_.danger :
                     control == buttons_[StartPause] && stage_ == Stage::Paused && !theme_.contrast ? theme_.warning :
                     theme_.ink_primary;
    auto* target = bar_painter_.begin(dc, area, graphics_.d2d.Get());
    if (!target) {
        const auto label = control == hud_[0] ? L"◎" : control == hud_[1] ? L"⌨" :
                           control == buttons_[Draw] ? L"✎" : control == buttons_[Trim] ? L"✂" :
                           control == buttons_[Finish] ? L"↓" : control == buttons_[AdjustArea] ? L"↔" :
                           cancel ? L"×" : copy ? prefs_.label(L"复制", L"Copy") :
                           start ? prefs_.label(L"立即录制", L"Start now") : stage_ == Stage::Paused ? L"▶" : L"Ⅱ";
        fallback(dc, area, font_, theme_, label, selected || primary, focused);
        return;
    }
    target->Clear(theme_.opaque_bar());
    Painter pen(*target, graphics_);
    if (primary) {
        auto theme = theme_;
        if (start && !theme.contrast) {
            theme.accent = color(0xffda3047);
            theme.accent_top = color(0xffed495a);
            theme.accent_bottom = color(0xffcb263e);
        }
        paint_primary_cta(pen, r, 7 * s, theme, hover, pressed, s);
    } else if (selected || hover || (cancel && !is_recording())) {
        pen.round(r, 5.5f * s, selected ? (theme_.contrast ? theme_.accent : theme_.active_soft_fill) :
                  hover ? theme_.hover_fill : theme_.control_bg);
        if (active) {
            auto edge = theme_.accent;
            if (!theme_.contrast) edge.a = 0.45f;
            pen.round_border(r.inflated(-1), 5 * s, edge, s);
        }
    }

    const auto glyph = [&](UiGlyph symbol, Point at, int radius = 9) {
        const int d = dip(radius, dpi_);
        draw_ui_glyph(*target, pen.brush(ink), bar_painter_.round_stroke(), symbol,
                      box({at.x - d, at.y - d, at.x + d, at.y + d}), ink, 1.4f * s);
    };
    const auto pt = [&](float x, float y) { return D2D1::Point2F(center.x + x * s, center.y + y * s); };
    const auto line = [&](float x, float y, float a, float b, float stroke = 1.3f) {
        target->DrawLine(pt(x, y), pt(a, b), pen.brush(ink), stroke * s, bar_painter_.round_stroke());
    };
    const auto ring = [&](float x, float y, float radius) {
        target->DrawEllipse(D2D1::Ellipse(pt(x, y), radius * s, radius * s), pen.brush(ink), 1.25f * s);
    };
    const auto play = [&](int cx) {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(graphics_.d2d->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
        const auto at = [&](float x, float y) { return D2D1::Point2F(cx + x * s, center.y + y * s); };
        sink->BeginFigure(at(-3.5f, -5), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(at(4.8f, 0));
        sink->AddLine(at(-3.5f, 5));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) target->FillGeometry(path.Get(), pen.brush(ink));
    };
    if (primary) {
        const auto text = copy ? prefs_.label(L"复制", L"Copy") : prefs_.label(L"立即录制", L"Start now");
        const int left = (r.width() - pen.measure(text, 12 * s, true).x - dip(17, dpi_)) / 2;
        const int x = left + dip(6, dpi_);
        if (copy) glyph(UiGlyph::Copy, {x, center.y}, 8);
        else play(x);
        pen.centered({left + dip(17, dpi_), 0, r.right - left, r.bottom}, text, 12 * s, ink, true);
    } else if (control == hud_[0]) {
        ring(-1, -1, 5.6f);
        ring(-1, -1, 2.9f);
        target->FillEllipse(D2D1::Ellipse(pt(3.1f, 3.1f), 4.1f * s, 4.1f * s),
                            pen.brush(active ? theme_.contrast ? theme_.accent : theme_.active_soft_fill : theme_.opaque_bar()));
        line(-0.6f, -0.6f, 5.1f, 1.9f);
        line(-0.6f, -0.6f, 1.6f, 5.3f);
        line(0, 0, 5.6f, 5.6f);
    } else if (control == hud_[1]) glyph(UiGlyph::Keyboard, center, 10);
    else if (control == buttons_[AdjustArea]) glyph(UiGlyph::Crop, center);
    else if (control == buttons_[Draw]) {
        ring(0, 0, 5.9f);
        for (float side : {-1.0f, 1.0f}) {
            line(side * 3.2f, 4.8f, side * 2.3f, 1.8f);
            line(side * 2.3f, 1.8f, 0, -3.1f);
        }
        line(0, -2.4f, 0, -1.0f);
        line(-1.4f, 1.8f, 1.4f, 1.8f);
    } else if (control == buttons_[StartPause]) {
        if (stage_ == Stage::Paused) play(center.x);
        else for (int x : {center.x - dip(4, dpi_), center.x + dip(1, dpi_)})
            pen.round({x, center.y - dip(5, dpi_), x + dip(3, dpi_), center.y + dip(5, dpi_)}, s, ink);
    } else if (control == buttons_[Trim]) {
        for (float side : {-1.0f, 1.0f}) {
            ring(-5, 3.5f * side, 2);
            line(-3.6f, 2.1f * side, 6.8f, -3.5f * side);
        }
    } else if (control == buttons_[Finish]) draw_capture_glyph(pen, Item::Save, center, 0.92f * s, ink);
    else if (cancel) draw_capture_glyph(pen, Item::Cancel, center, 0.92f * s, ink);
    if (focused) pen.round_border(r.inflated(-2), 4 * s,
                                  primary || (selected && theme_.contrast) ? theme_.on_accent : theme_.accent,
                                  std::max(1.0f, 1.5f * s));
    bar_painter_.end();
}

} // namespace wsnip::win
