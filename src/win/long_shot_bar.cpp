#include "win/long_shot.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <cmath>

namespace wsnip::win {
namespace {

void fallback(HDC dc, RECT area, HFONT font, D2D1_COLOR_F background, D2D1_COLOR_F ink, const wchar_t* text) {
    const int saved = SaveDC(dc);
    SetDCBrushColor(dc, to_colorref(background));
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (font) SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, to_colorref(ink));
    DrawTextW(dc, text, -1, &area, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (saved) RestoreDC(dc, saved);
}

void play_symbol(Painter& pen, Point center, float scale, D2D1_COLOR_F ink) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(pen.graphics().d2d->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
    const auto at = [&](float x, float y) { return D2D1::Point2F(center.x + x * scale, center.y + y * scale); };
    sink->BeginFigure(at(-3.4f, -4.8f), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(at(4.7f, 0));
    sink->AddLine(at(-3.4f, 4.8f));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) pen.target().FillGeometry(path.Get(), pen.brush(ink));
}

} // namespace

LRESULT CALLBACK LongShot::track_button(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<LongShot*>(data);
    if (message == WM_MOUSEMOVE && self.hovered_ != window) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
        if (TrackMouseEvent(&track)) {
            if (self.hovered_) InvalidateRect(self.hovered_, nullptr, FALSE);
            self.hovered_ = window;
            InvalidateRect(window, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE || message == WM_NCDESTROY || (message == WM_ENABLE && !wp)) {
        if (self.hovered_ == window) {
            self.hovered_ = nullptr;
            InvalidateRect(window, nullptr, FALSE);
        }
        if (message == WM_NCDESTROY) RemoveWindowSubclass(window, track_button, id);
    }
    return DefSubclassProc(window, message, wp, lp);
}

void LongShot::install_tips() {
    tips_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, controls_.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!tips_) return;
    set_excluded_from_capture(tips_);
    SendMessageW(tips_, TTM_SETMAXTIPWIDTH, 0, dip(330, dpi_));
    SendMessageW(tips_, TTM_SETDELAYTIME, TTDT_INITIAL, 350);
    TOOLINFOW info{};
    // No reserved fields needed. The v2 prefix also works on a legacy common-controls host.
    info.cbSize = TTTOOLINFOW_V2_SIZE;
    info.hwnd = controls_.hwnd;
    info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    info.lpszText = LPSTR_TEXTCALLBACKW;
    const auto add = [&](HWND control) {
        info.uId = reinterpret_cast<UINT_PTR>(control);
        SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    };
    for (auto button : buttons_) add(button);
    add(status_);
}

const wchar_t* LongShot::tooltip(HWND child) const {
    if (child == status_) return displayed_status_.c_str();
    switch (static_cast<Action>(GetDlgCtrlID(child) - button_base)) {
    case Action::Auto: return auto_pilot_ ? prefs_.label(L"停止自动滚动", L"Stop automatic scrolling")
        : prefs_.label(L"自动滚动，手动滚动即可接管", L"Scroll automatically. Scroll manually to take over.");
    case Action::Axis: return axis_ == ScrollAxis::Vertical
        ? prefs_.label(L"当前纵向，点击切换为横向", L"Vertical capture. Switch to horizontal.")
        : prefs_.label(L"当前横向，点击切换为纵向", L"Horizontal capture. Switch to vertical.");
    case Action::Undo: return prefs_.label(L"撤回上一段拼接 · Ctrl+Z", L"Undo the last strip · Ctrl+Z");
    case Action::Annotate: return prefs_.label(L"完成并标注长图 · E", L"Finish and annotate · E");
    case Action::Ocr: return prefs_.label(L"长图识字 · T", L"Recognize text · T");
    case Action::Translate: return prefs_.label(L"翻译长图 · Y", L"Translate capture · Y");
    case Action::Pin: return prefs_.label(L"将长图贴到屏幕", L"Pin capture to the screen");
    case Action::Save: return prefs_.label(L"保存到默认目录 · Ctrl+S，按住 Shift 或 Alt 另存为",
                                           L"Quick save · Ctrl+S. Hold Shift or Alt for Save as.");
    case Action::Cancel: return prefs_.label(L"取消长截图 · Esc", L"Cancel capture · Esc");
    case Action::Copy: return prefs_.label(L"完成并复制长图 · Ctrl+Enter", L"Done and copy · Ctrl+Enter");
    }
    return L"";
}

void LongShot::shape_controls() {
    // Keep the full native status label, but let clicks through the gap
    // between it and the bar. Status changes must not move the buttons.
    auto box = layout_.status;
    const float scale = dpi_ / 96.0f;
    const auto text = graphics_.layout(displayed_status_, 11.5f * scale, true);
    DWRITE_TEXT_METRICS metrics{};
    if (text && SUCCEEDED(text->GetMetrics(&metrics))) {
        const int width = std::min(box.width(), static_cast<int>(std::ceil(metrics.width)) + dip(34, dpi_));
        const int left = (box.width() - width) / 2;
        box.left = left;
        box.right = left + width;
        if (width == layout_.status.width()) {
            text->SetMaxWidth(static_cast<float>(width - dip(32, dpi_)));
            text->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            text->GetMetrics(&metrics);
        }
        const int height = std::clamp(static_cast<int>(std::ceil(metrics.height)) + dip(8, dpi_),
                                      dip(24, dpi_), box.height());
        box.top = box.bottom - height;
    }
    if (box == status_box_) return;
    status_box_ = box;
    SetWindowPos(status_, nullptr, box.left, box.top, box.width(), box.height(), SWP_NOZORDER | SWP_NOACTIVATE);
    const auto round = [&](Rect r, int radius) {
        const int diameter = dip(2 * radius, dpi_);
        return CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, diameter, diameter);
    };
    auto bar = round(layout_.bar, 9);
    const auto pill = round(box, 7);
    if (bar && pill && CombineRgn(bar, bar, pill, RGN_OR) != ERROR && SetWindowRgn(controls_.hwnd, bar, TRUE))
        bar = nullptr;
    if (bar) DeleteObject(bar);
    if (pill) DeleteObject(pill);
}

void LongShot::paint_bar(HDC dc) {
    const auto r = layout_.bar;
    const auto area = native(r);
    if (auto* target = ui_painter_.begin(dc, area, graphics_.d2d.Get())) {
        const float scale = dpi_ / 96.0f;
        target->Clear(theme_.opaque_bar());
        Painter pen(*target, graphics_);
        pen.round_border({0, 0, r.width(), r.height()}, 9 * scale, theme_.contrast ? palette_.edge : theme_.border_strong,
                         std::max(1.0f, scale));
        ui_painter_.end();
    } else fallback(dc, area, font_, palette_.panel, palette_.ink, L"");
}

void LongShot::paint_status(const DRAWITEMSTRUCT& item) {
    const auto r = rect(item.rcItem);
    const float scale = dpi_ / 96.0f;
    auto* target = ui_painter_.begin(item.hDC, item.rcItem, graphics_.d2d.Get());
    if (!target) return fallback(item.hDC, item.rcItem, font_, palette_.panel, palette_.ink, displayed_status_.c_str());
    target->Clear(theme_.opaque_bar());
    Painter pen(*target, graphics_);
    pen.round_border(r, 6.5f * scale, theme_.contrast ? palette_.edge : theme_.border_strong, std::max(1.0f, scale));
    const bool warning = step_ == ScrollStep::LostOverlap || step_ == ScrollStep::Limit || auto_waiting_ || preview_.gap_count;
    const auto dot = theme_.contrast ? palette_.ink : capture_failed_ ? theme_.danger : warning ? theme_.warning :
                     recently_aligned_ || reached_edge_ ? theme_.success : theme_.accent;
    const Point center{dip(12, dpi_), r.height() / 2};
    auto halo = dot;
    halo.a = 0.16f;
    pen.circle(center, 5.5f * scale, halo);
    pen.circle(center, 3 * scale, dot);
    const float left = static_cast<float>(dip(22, dpi_));
    const auto label = graphics_.layout(displayed_status_, 11.5f * scale, true,
        static_cast<float>(r.width() - dip(32, dpi_)), static_cast<float>(r.height()));
    if (label) {
        label->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        label->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        target->DrawTextLayout({left, 0}, label.Get(), pen.brush(theme_.ink_primary), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    ui_painter_.end();
}

void LongShot::paint_button(const DRAWITEMSTRUCT& item) {
    const auto action = static_cast<Action>(item.CtlID - button_base);
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool hover = !disabled && item.hwndItem == hovered_;
    const bool primary = action == Action::Copy && !disabled;
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const bool active = !disabled && ((action == Action::Auto && auto_pilot_) || (action == Action::Axis && horizontal));
    const bool selected = active || pressed;
    const auto r = rect(item.rcItem);
    const float scale = dpi_ / 96.0f;
    auto ink = disabled ? theme_.ink_muted : primary || (theme_.contrast && selected) ? theme_.on_accent :
               selected ? theme_.accent : action == Action::Cancel && !theme_.contrast ? theme_.danger : theme_.ink_primary;
    if (disabled && theme_.contrast) {
        const auto gray = GetSysColor(COLOR_GRAYTEXT);
        ink = D2D1::ColorF(GetRValue(gray) / 255.0f, GetGValue(gray) / 255.0f, GetBValue(gray) / 255.0f);
    } else if (disabled) ink.a = 0.45f;
    auto* target = ui_painter_.begin(item.hDC, item.rcItem, graphics_.d2d.Get());
    if (!target) {
        const wchar_t* labels[]{L"Auto", horizontal ? L"↔" : L"↕", L"↶", L"E", L"T", L"Y", L"P", L"S", L"×", L"✓"};
        auto bounds = item.rcItem;
        fallback(item.hDC, bounds, font_, primary || (theme_.contrast && selected) ? theme_.accent : theme_.opaque_bar(),
                 ink, action == Action::Auto ? caption(action) : labels[static_cast<size_t>(action)]);
        if (focused) DrawFocusRect(item.hDC, &bounds);
        return;
    }
    target->Clear(theme_.opaque_bar());
    Painter pen(*target, graphics_);
    if (primary) {
        paint_primary_cta(pen, r, 6.5f * scale, theme_, hover, pressed, scale);
    } else if (selected || hover) {
        pen.round(r, 5.5f * scale, selected ? (theme_.contrast ? theme_.accent : theme_.active_soft_fill) : theme_.hover_fill);
        if (selected) {
            auto edge = theme_.accent;
            if (!theme_.contrast) edge.a = 0.4f;
            pen.round_border(r.inflated(-1), 5 * scale, edge, scale);
        }
    }
    const Point center{r.width() / 2, r.height() / 2};
    if (action == Action::Auto || action == Action::Copy) {
        const bool copy = action == Action::Copy;
        const auto text = copy ? prefs_.label(L"完成", L"Done") : auto_pilot_ ? prefs_.label(L"停止滚动", L"Stop")
                                                                                : prefs_.label(L"自动滚动", L"Auto");
        const auto size = pen.measure(text, 12 * scale, true);
        const int x = (r.width() - size.x - dip(16, dpi_)) / 2;
        const int cx = x + dip(5, dpi_), cy = center.y, radius = dip(7, dpi_);
        if (!copy && !auto_pilot_) play_symbol(pen, {cx, cy}, scale, ink);
        else draw_ui_glyph(*target, pen.brush(ink), ui_painter_.round_stroke(), copy ? UiGlyph::Check : UiGlyph::Pause,
                           box({cx - radius, cy - radius, cx + radius, cy + radius}), ink, 1.45f * scale);
        pen.text({x + dip(16, dpi_), cy - size.y / 2}, text, 12 * scale, ink, true);
    } else if (action == Action::Axis || action == Action::Annotate) {
        const bool sideways = action == Action::Axis && horizontal;
        const auto at = [&](float offset, float side) {
            return D2D1::Point2F(center.x + scale * (sideways ? offset : side),
                                 center.y + scale * (sideways ? side : offset));
        };
        const auto line = [&](float a, float b, float c, float d) {
            target->DrawLine(at(a, b), at(c, d), pen.brush(ink), 1.4f * scale, ui_painter_.round_stroke());
        };
        if (action == Action::Annotate) {
            for (float sign : {-1.0f, 1.0f}) {
                line(5.8f, sign * 3.4f, 0.4f, sign * 2.3f);
                line(0.4f, sign * 2.3f, -5.2f, 0);
            }
            line(-3.1f, 0, -1.2f, 0);
            line(-0.5f, -1.6f, -0.5f, 1.6f);
        } else {
            line(-5.6f, 0, 5.6f, 0);
            for (float sign : {-1.0f, 1.0f}) {
                line(sign * 2.4f, -3.2f, sign * 5.6f, 0);
                line(sign * 2.4f, 3.2f, sign * 5.6f, 0);
            }
        }
    } else {
        constexpr Item icons[]{Item::Undo, Item::Pen, Item::Ocr, Item::Translate, Item::Pin, Item::Save, Item::Cancel};
        const auto icon = icons[static_cast<size_t>(action) - static_cast<size_t>(Action::Undo)];
        draw_capture_glyph(pen, icon, center, 0.94f * scale, ink);
    }
    if (focused) pen.round_border(r.inflated(-2), 4 * scale,
                                  primary || (selected && theme_.contrast) ? theme_.on_accent : theme_.accent,
                                  std::max(1.0f, 1.5f * scale));
    ui_painter_.end();
}

} // namespace wsnip::win
