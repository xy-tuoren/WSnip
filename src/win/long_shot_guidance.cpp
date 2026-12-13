#include "win/long_shot.hpp"

namespace wsnip::win {
namespace {
bool frame_excluded(HWND window) {
    DWORD affinity{};
    return GetWindowDisplayAffinity(window, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE;
}

COLORREF gdi_color(D2D1_COLOR_F value) {
    return RGB(static_cast<int>(value.r * 255 + 0.5f), static_cast<int>(value.g * 255 + 0.5f),
               static_cast<int>(value.b * 255 + 0.5f));
}
}

bool LongShot::shape_frame(Rect badge) {
    const int edge = dip(2, dpi_);
    const int w = region_.width() + edge * 2, h = region_.height() + edge * 2;
    const auto mask = CreateRectRgn(0, 0, w, h), hole = CreateRectRgn(edge, edge, w - edge, h - edge);
    bool ok = mask && hole && CombineRgn(mask, mask, hole, RGN_DIFF) != ERROR;
    if (hole) DeleteObject(hole);
    if (ok && !badge.empty()) {
        const auto pill = CreateRoundRectRgn(badge.left, badge.top, badge.right + 1, badge.bottom + 1, badge.height(), badge.height());
        ok = pill && CombineRgn(mask, mask, pill, RGN_OR) != ERROR;
        if (pill) DeleteObject(pill);
    }
    if (ok && SetWindowRgn(frame_.hwnd, mask, TRUE)) {
        visible_hint_ = badge;
        return true; // The window owns the region.
    }
    if (mask) DeleteObject(mask);
    return false;
}

void LongShot::prepare_hint() {
    // Only draw inside the capture if the compositor can omit the entire ring and badge.
    if (!frame_excluded(frame_.hwnd)) return;
    const auto dc = GetDC(frame_.hwnd);
    if (!dc) return;
    const auto font = SelectObject(dc, font_ ? static_cast<HGDIOBJ>(font_) : GetStockObject(DEFAULT_GUI_FONT));
    const auto text = prefs_.label(L"往回滚一点", L"Scroll back a little");
    SIZE measured{};
    GetTextExtentPoint32W(dc, text, lstrlenW(text), &measured);
    if (font && font != HGDI_ERROR) SelectObject(dc, font);
    ReleaseDC(frame_.hwnd, dc);
    const auto badge = scroll_hint_badge({region_.width(), region_.height()}, dpi_, measured.cx);
    const int edge = dip(2, dpi_);
    if (!badge.empty()) hint_layout_ = badge.offset(edge, edge);
}

void LongShot::sync_hint() {
    const bool paused = !preview_.gap_count && !exporting_ && !capture_failed_ && !auto_pilot_ && step_ == ScrollStep::LostOverlap;
    if (paused == manual_guide_) return;
    manual_guide_ = paused;
    const auto wanted = paused && frame_excluded(frame_.hwnd) ? hint_layout_ : Rect{};
    if (wanted != visible_hint_) {
        shape_frame(wanted);
        if (!visible_hint_.empty() && (wanted.empty() || !frame_excluded(frame_.hwnd)) && !shape_frame({}))
            ShowWindow(frame_.hwnd, SW_HIDE);
    }
    InvalidateRect(frame_.hwnd, nullptr, FALSE);
    InvalidateRect(preview_panel_.hwnd, nullptr, FALSE);
}

const wchar_t* LongShot::pause_direction() const {
    const bool start = preview_.last_extension == ScrollEdge::Start;
    if (axis_ == ScrollAxis::Vertical)
        return start ? prefs_.label(L"拼接暂停，请向下慢滚一点。", L"Paused. Scroll down a little to reconnect.") :
                       prefs_.label(L"拼接暂停，请向上慢滚一点。", L"Paused. Scroll up a little to reconnect.");
    return start ? prefs_.label(L"拼接暂停，请向右慢滚一点。", L"Paused. Scroll right a little to reconnect.") :
                   prefs_.label(L"拼接暂停，请向左慢滚一点。", L"Paused. Scroll left a little to reconnect.");
}

void LongShot::paint_hint(HDC dc) {
    const auto badge = visible_hint_;
    const int saved = SaveDC(dc);
    if (!saved) return;
    auto outline = CreatePen(PS_SOLID, dip(2, dpi_), gdi_color(palette_.blue));
    SelectObject(dc, outline ? static_cast<HGDIOBJ>(outline) : GetStockObject(DC_PEN));
    SetDCPenColor(dc, gdi_color(palette_.blue));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, gdi_color(palette_.panel));
    RoundRect(dc, badge.left + 1, badge.top + 1, badge.right, badge.bottom, badge.height(), badge.height());
    const bool with_text = badge.width() > badge.height();
    const Point center{badge.left + (with_text ? dip(21, dpi_) : badge.width() / 2), badge.top + badge.height() / 2};
    const int sign = preview_.last_extension == ScrollEdge::Start ? 1 : -1;
    const Point direction = axis_ == ScrollAxis::Vertical ? Point{0, sign} : Point{sign, 0};
    const auto arrow_point = [&](int along, int across) {
        return Point{center.x + direction.x * along - direction.y * across, center.y + direction.y * along + direction.x * across};
    };
    const int half = dip(8, dpi_);
    const auto tip = arrow_point(half, 0), tail = arrow_point(-half, 0);
    MoveToEx(dc, tail.x, tail.y, nullptr); LineTo(dc, tip.x, tip.y);
    for (const int side : {-1, 1}) {
        const auto arm = arrow_point(dip(1, dpi_), side * dip(6, dpi_));
        MoveToEx(dc, arm.x, arm.y, nullptr); LineTo(dc, tip.x, tip.y);
    }
    if (with_text) {
        auto label = native(badge); label.left += dip(37, dpi_);
        SelectObject(dc, font_ ? static_cast<HGDIOBJ>(font_) : GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, gdi_color(palette_.ink));
        DrawTextW(dc, prefs_.label(L"往回滚一点", L"Scroll back a little"), -1, &label, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    RestoreDC(dc, saved);
    if (outline) DeleteObject(outline);
}

void LongShot::paint_pause_edge(Painter& pen, Rect image) {
    const bool horizontal = axis_ == ScrollAxis::Horizontal;
    const float font = 11.0f * dpi_ / 96;
    const auto text = prefs_.label(L"停在这里", L"Stopped here");
    const auto marker = scroll_edge_marker(image, horizontal, preview_.last_extension == ScrollEdge::Start, dpi_, pen.measure(text, font, true));
    const int length = horizontal ? marker.to.y - marker.from.y : marker.to.x - marker.from.x;
    const int dash = dip(5, dpi_), gap = dip(3, dpi_);
    for (int n = 0; n <= length; n += dash + gap) {
        const int end = std::min(length, n + dash);
        const auto p = [&](int offset) { return Point{marker.from.x + (horizontal ? 0 : offset), marker.from.y + (horizontal ? offset : 0)}; };
        pen.line(p(n), p(end), palette_.blue, static_cast<float>(dip(2, dpi_)));
    }
    if (!marker.label.empty()) {
        pen.round(marker.label, static_cast<float>(dip(4, dpi_)), palette_.blue_fill);
        pen.centered(marker.label, text, font, palette_.on_blue, true);
    }
}
} // namespace wsnip::win
