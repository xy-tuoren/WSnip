#include "win/ui_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <dwmapi.h>
#include <iterator>

namespace wsnip::win {
namespace {
constexpr DWORD dwm_attr_immersive_dark = 20;
constexpr DWORD dwm_attr_corner_preference = 33;
constexpr DWORD dwm_attr_border_color = 34;
constexpr DWORD dwm_attr_caption_color = 35;
constexpr DWORD dwm_attr_system_backdrop = 38;

constexpr DWORD dwm_backdrop_none = 1;
constexpr DWORD dwm_backdrop_main_window = 2;      // Mica
constexpr DWORD dwm_backdrop_transient_window = 3; // Desktop Acrylic
constexpr DWORD dwm_backdrop_tabbed_window = 4;    // Mica Alt

D2D1_COLOR_F blend(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float alpha) {
    c.a = std::clamp(alpha, 0.0f, 1.0f);
    return c;
}

D2D1_COLOR_F sys_d2d_color(int index) {
    const auto value = GetSysColor(index);
    return D2D1::ColorF(GetRValue(value) / 255.0f, GetGValue(value) / 255.0f, GetBValue(value) / 255.0f);
}

ComPtr<ID2D1LinearGradientBrush> vertical_gradient(ID2D1RenderTarget& target, Rect bounds, D2D1_COLOR_F top, D2D1_COLOR_F bottom) {
    D2D1_GRADIENT_STOP stops[2]{{0.0f, top}, {1.0f, bottom}};
    ComPtr<ID2D1GradientStopCollection> collection;
    if (FAILED(target.CreateGradientStopCollection(stops, 2, &collection))) return {};
    ComPtr<ID2D1LinearGradientBrush> brush;
    const auto props = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(static_cast<float>(bounds.left), static_cast<float>(bounds.top)),
        D2D1::Point2F(static_cast<float>(bounds.left), static_cast<float>(bounds.bottom)));
    if (FAILED(target.CreateLinearGradientBrush(props, collection.Get(), &brush))) return {};
    return brush;
}
} // namespace

COLORREF to_colorref(D2D1_COLOR_F value) {
    const auto channel = [](float v) -> BYTE {
        return static_cast<BYTE>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    return RGB(channel(value.r), channel(value.g), channel(value.b));
}

bool system_transparency_enabled() {
    DWORD enabled = 1;
    DWORD bytes = sizeof(enabled);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes);
    return enabled != 0;
}

bool windows_11_backdrop_supported() {
    static const bool supported = []() {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return false;
        const auto get_version = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (!get_version) return false;
        OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (get_version(&info) != 0) return false;
        return info.dwMajorVersion > 10 || (info.dwMajorVersion == 10 && info.dwBuildNumber >= 22621);
    }();
    return supported;
}

SurfaceStyle effective_surface_style(SurfaceStyle configured) {
    if (configured < SurfaceStyle::Classic || configured > SurfaceStyle::Glass) return SurfaceStyle::Classic;
    if (high_contrast() || !system_transparency_enabled()) return SurfaceStyle::Classic;
    return configured;
}

UiTheme UiTheme::load(Appearance appearance, SurfaceStyle style) {
    UiTheme t{};
    t.contrast = high_contrast();
    t.dark = !t.contrast && dark_appearance(appearance);
    t.surface = effective_surface_style(style);

    if (t.contrast) {
        const auto bg = sys_d2d_color(COLOR_WINDOW);
        const auto fg = sys_d2d_color(COLOR_WINDOWTEXT);
        const auto hi = sys_d2d_color(COLOR_HIGHLIGHT);
        const auto on_hi = sys_d2d_color(COLOR_HIGHLIGHTTEXT);
        t.canvas_bg = t.bar_bg = t.card_bg = t.control_bg = t.seg_track_bg = t.switch_off_bg = t.input_bg =
            t.porcelain_top = t.porcelain_bottom = bg;
        t.control_hover = t.seg_active_bg = t.hover_fill = bg;
        t.active_soft_fill = hi;
        t.porcelain_specular = t.border_hairline = t.border_strong = t.divider = fg;
        t.ink_primary = t.ink_secondary = t.ink_muted = fg;
        t.accent = t.accent_top = t.accent_bottom = hi;
        t.on_accent = on_hi;
        t.success = t.warning = t.danger = hi;
        return t;
    }

    if (t.dark) {
        t.canvas_bg = color(0xff111317);
        t.bar_bg = t.surface == SurfaceStyle::Classic ? color(0xff15181e)
                 : t.surface == SurfaceStyle::Frosted ? color(0xe0181c23) : color(0xcc161b24);
        t.card_bg = t.surface == SurfaceStyle::Classic ? color(0xff1b1f26)
                  : t.surface == SurfaceStyle::Frosted ? color(0xd81f242e) : color(0xc41d2330);
        t.control_bg = color(0xff252a34);
        t.control_hover = color(0xff303744);
        t.seg_track_bg = color(0xff13161b);
        t.seg_active_bg = color(0xff313846);
        t.switch_off_bg = color(0xff2c323d);
        t.input_bg = color(0xff13161b);
        t.porcelain_top = t.surface == SurfaceStyle::Classic ? color(0xff252932)
                        : t.surface == SurfaceStyle::Frosted ? color(0xeb242934) : color(0xd9222836);
        t.porcelain_bottom = t.surface == SurfaceStyle::Classic ? color(0xff1a1d25)
                           : t.surface == SurfaceStyle::Frosted ? color(0xeb1a1e28) : color(0xd9171c27);
        t.porcelain_specular = t.surface == SurfaceStyle::Glass ? color(0x3dffffff) : color(0x24ffffff);
        t.hover_fill = color(0x1affffff);
        t.active_soft_fill = color(0x334790ff);
        t.border_hairline = t.surface == SurfaceStyle::Glass ? color(0x38ffffff) : color(0x1cffffff);
        t.border_strong = t.surface == SurfaceStyle::Glass ? color(0x4cffffff) : color(0x2bffffff);
        t.divider = color(0x14ffffff);
        t.ink_primary = color(0xfff2f5fa);
        t.ink_secondary = color(0xffa3afc2);
        t.ink_muted = color(0xff7a8699);
        t.accent = color(0xff4f90ff);
        t.accent_top = color(0xff367af1);
        t.accent_bottom = color(0xff2664da);
        t.on_accent = color(0xffffffff);
        t.success = color(0xff34d399);
        t.warning = color(0xfff59e0b);
        t.danger = color(0xfff87171);
    } else {
        t.canvas_bg = color(0xfff5f6f9);
        t.bar_bg = t.surface == SurfaceStyle::Classic ? color(0xfffafbfd)
                 : t.surface == SurfaceStyle::Frosted ? color(0xeaf8fafd) : color(0xdbf6f9ff);
        t.card_bg = t.surface == SurfaceStyle::Classic ? color(0xffffffff)
                  : t.surface == SurfaceStyle::Frosted ? color(0xebffffff) : color(0xdcffffff);
        t.control_bg = color(0xfffbfcfe);
        t.control_hover = color(0xffeff2f8);
        t.seg_track_bg = color(0xffeef1f6);
        t.seg_active_bg = color(0xffffffff);
        t.switch_off_bg = color(0xffd8dee7);
        t.input_bg = color(0xffffffff);
        t.porcelain_top = t.surface == SurfaceStyle::Classic ? color(0xffffffff)
                        : t.surface == SurfaceStyle::Frosted ? color(0xf0ffffff) : color(0xe2ffffff);
        t.porcelain_bottom = t.surface == SurfaceStyle::Classic ? color(0xfff4f7fa)
                           : t.surface == SurfaceStyle::Frosted ? color(0xecf2f6fb) : color(0xdcf0f5fc);
        t.porcelain_specular = color(0xf2ffffff);
        t.hover_fill = color(0x120f1c38);
        t.active_soft_fill = color(0x210c6ef3);
        t.border_hairline = color(0x1c141f33);
        t.border_strong = color(0x2b141f38);
        t.divider = color(0x120f1a2e);
        t.ink_primary = color(0xff141923);
        t.ink_secondary = color(0xff515b6d);
        t.ink_muted = color(0xff798395);
        t.accent = color(0xff0c6ef3);
        t.accent_top = color(0xff256fef);
        t.accent_bottom = color(0xff185ad7);
        t.on_accent = color(0xffffffff);
        t.success = color(0xff0d9468);
        t.warning = color(0xffd87706);
        t.danger = color(0xffdc2626);
    }
    return t;
}

void apply_window_chrome(HWND window, Appearance appearance, SurfaceStyle style, SurfaceRole role, bool small_corners) {
    if (!window) return;
    const auto theme = UiTheme::load(appearance, style);
    const BOOL dark = theme.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(window, dwm_attr_immersive_dark, &dark, sizeof(dark));

    const DWORD corners = small_corners ? DWMWCP_ROUNDSMALL : DWMWCP_ROUND;
    DwmSetWindowAttribute(window, dwm_attr_corner_preference, &corners, sizeof(corners));

    if (!theme.contrast) {
        const COLORREF border = to_colorref(theme.dark ? color(0xff343b49) : color(0xffd4dbe6));
        DwmSetWindowAttribute(window, dwm_attr_border_color, &border, sizeof(border));
        if (role == SurfaceRole::Window) {
            const COLORREF caption = to_colorref(theme.canvas_bg);
            DwmSetWindowAttribute(window, dwm_attr_caption_color, &caption, sizeof(caption));
        }
    }

    if (windows_11_backdrop_supported()) {
        DWORD backdrop = dwm_backdrop_none;
        if (!theme.contrast && theme.surface != SurfaceStyle::Classic) {
            if (role == SurfaceRole::Window) {
                backdrop = theme.surface == SurfaceStyle::Glass ? dwm_backdrop_tabbed_window : dwm_backdrop_main_window;
            } else if (role == SurfaceRole::FloatingPanel) {
                backdrop = dwm_backdrop_transient_window;
            }
        }
        DwmSetWindowAttribute(window, dwm_attr_system_backdrop, &backdrop, sizeof(backdrop));
    }
}

void paint_porcelain_panel(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale, bool draw_shadow) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const float cr = std::min(radius, std::min(bounds.width(), bounds.height()) * 0.5f);

    if (draw_shadow && !theme.contrast) {
        // Layered soft contact + ambient shadow matching MSnip's floating bar elevation.
        const float outer_alpha = theme.dark ? 0.24f : 0.10f;
        const float inner_alpha = theme.dark ? 0.34f : 0.16f;
        pen.round(bounds.inflated(std::max(1, static_cast<int>(std::lround(2.0f * scale)))).offset(0, std::max(1, static_cast<int>(std::lround(3.0f * scale)))),
                  cr + 2.0f * scale, with_alpha(color(0xff0a1429), outer_alpha));
        pen.round(bounds.offset(0, std::max(1, static_cast<int>(std::lround(1.5f * scale)))),
                  cr, with_alpha(color(0xff0a1429), inner_alpha));
    }

    const D2D1_RECT_F rect_f = D2D1::RectF(bounds.left + 0.5f, bounds.top + 0.5f, bounds.right - 0.5f, bounds.bottom - 0.5f);
    const auto rounded = D2D1::RoundedRect(rect_f, cr, cr);

    if (theme.contrast) {
        target.FillRoundedRectangle(rounded, pen.brush(theme.card_bg));
        target.DrawRoundedRectangle(rounded, pen.brush(theme.border_strong), std::max(1.0f, 1.5f * scale));
        return;
    }

    if (const auto grad = vertical_gradient(target, bounds, theme.porcelain_top, theme.porcelain_bottom)) {
        target.FillRoundedRectangle(rounded, grad.Get());
    } else {
        target.FillRoundedRectangle(rounded, pen.brush(theme.card_bg));
    }

    // Top 1px specular inner bevel highlight clipped to upper band.
    const float clip_h = std::min(std::max(3.0f * scale, cr * 0.75f), bounds.height() * 0.42f);
    target.PushAxisAlignedClip(D2D1::RectF(rect_f.left, rect_f.top, rect_f.right, rect_f.top + clip_h),
                               D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const D2D1_RECT_F spec_rect = D2D1::RectF(rect_f.left + 0.75f, rect_f.top + 0.75f, rect_f.right - 0.75f, rect_f.bottom - 0.75f);
    target.DrawRoundedRectangle(D2D1::RoundedRect(spec_rect, std::max(1.0f, cr - 0.75f), std::max(1.0f, cr - 0.75f)),
                                pen.brush(theme.porcelain_specular), std::max(1.0f, 1.0f * scale));
    target.PopAxisAlignedClip();

    // Crisp outer hairline stroke.
    target.DrawRoundedRectangle(rounded, pen.brush(theme.border_strong), std::max(1.0f, 1.0f * scale));
}

void paint_primary_cta(Painter& pen, Rect bounds, float radius, const UiTheme& theme, bool hovered, bool pressed, float scale) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const float cr = std::min(radius, std::min(bounds.width(), bounds.height()) * 0.5f);
    const D2D1_RECT_F r = box(bounds);
    const auto rounded = D2D1::RoundedRect(r, cr, cr);

    if (theme.contrast) {
        target.FillRoundedRectangle(rounded, pen.brush(theme.accent));
        return;
    }

    D2D1_COLOR_F top = theme.accent_top;
    D2D1_COLOR_F bottom = theme.accent_bottom;
    if (pressed) {
        top = blend(theme.accent_bottom, color(0xff000000), 0.10f);
        bottom = blend(theme.accent_top, color(0xff000000), 0.08f);
    } else if (hovered) {
        top = blend(theme.accent_top, color(0xffffffff), 0.08f);
        bottom = blend(theme.accent_bottom, color(0xffffffff), 0.05f);
    }

    if (const auto grad = vertical_gradient(target, bounds, top, bottom)) {
        target.FillRoundedRectangle(rounded, grad.Get());
    } else {
        target.FillRoundedRectangle(rounded, pen.brush(top));
    }

    // Subtle top specular highlight on primary CTA.
    const float top_clip = std::max(2.5f * scale, bounds.height() * 0.38f);
    target.PushAxisAlignedClip(D2D1::RectF(r.left, r.top, r.right, r.top + top_clip), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const D2D1_RECT_F inner = D2D1::RectF(r.left + 0.75f, r.top + 0.75f, r.right - 0.75f, r.bottom - 0.75f);
    target.DrawRoundedRectangle(D2D1::RoundedRect(inner, std::max(1.0f, cr - 0.75f), std::max(1.0f, cr - 0.75f)),
                                pen.brush(with_alpha(color(0xffffffff), pressed ? 0.10f : (hovered ? 0.30f : 0.24f))),
                                std::max(1.0f, 1.0f * scale));
    target.PopAxisAlignedClip();

    // Crisp outer dark hairline.
    const D2D1_RECT_F edge = D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f);
    target.DrawRoundedRectangle(D2D1::RoundedRect(edge, std::max(1.0f, cr - 0.5f), std::max(1.0f, cr - 0.5f)),
                                pen.brush(with_alpha(color(0xff000000), theme.dark ? 0.34f : 0.14f)),
                                std::max(0.75f, 0.75f * scale));
}

void paint_surface_card(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const D2D1_RECT_F r = D2D1::RectF(bounds.left + 0.5f, bounds.top + 0.5f, bounds.right - 0.5f, bounds.bottom - 0.5f);
    const float cr = std::min(radius, std::min(bounds.width(), bounds.height()) * 0.5f);
    const auto rounded = D2D1::RoundedRect(r, cr, cr);
    target.FillRoundedRectangle(rounded, pen.brush(theme.card_bg));
    target.DrawRoundedRectangle(rounded, pen.brush(theme.contrast ? theme.border_strong : theme.border_hairline),
                                std::max(1.0f, 1.0f * scale));
}

void paint_toggle_switch(Painter& pen, Rect bounds, bool on, bool hovered, bool focused, const UiTheme& theme, float scale) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const D2D1_RECT_F track = D2D1::RectF(bounds.left + 0.5f, bounds.top + 0.5f, bounds.right - 0.5f, bounds.bottom - 0.5f);
    const float radius = (track.bottom - track.top) * 0.5f;
    const auto rounded = D2D1::RoundedRect(track, radius, radius);

    const auto fill = on ? theme.accent : (hovered ? theme.border_strong : theme.switch_off_bg);
    const auto stroke = (on || focused) ? theme.accent : theme.border_hairline;
    target.FillRoundedRectangle(rounded, pen.brush(fill));
    target.DrawRoundedRectangle(rounded, pen.brush(stroke), std::max(1.0f, (focused ? 1.5f : 1.0f) * scale));

    const float pad = 3.0f * scale;
    const float diameter = std::max(4.0f, (track.bottom - track.top) - pad * 2.0f);
    const float knob_r = diameter * 0.5f;
    const float cx = on ? (track.right - pad - knob_r) : (track.left + pad + knob_r);
    const float cy = (track.top + track.bottom) * 0.5f;
    if (!theme.contrast) {
        target.FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 0.8f * scale), knob_r, knob_r),
                           pen.brush(color(0x40000000)));
    }
    target.FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), knob_r, knob_r),
                       pen.brush(theme.contrast ? (on ? theme.on_accent : theme.ink_primary) : color(0xffffffff)));
}

void paint_badge_pill(Painter& pen, Rect bounds, std::wstring_view text, float font_size, const UiTheme& theme, bool accented, float scale) {
    if (bounds.empty()) return;
    const float cr = bounds.height() * 0.5f;
    pen.round(bounds, cr, accented ? theme.active_soft_fill : theme.hover_fill);
    pen.round_border(bounds, cr, accented ? theme.accent : theme.border_hairline, std::max(1.0f, 1.0f * scale));
    pen.centered(bounds, text, font_size, accented ? theme.accent : theme.ink_secondary, true);
}

bool draw_themed_button_cd(const NMCUSTOMDRAW& draw, HFONT font, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, bool primary, bool active) {
    if (theme.contrast) return false;
    const HWND control = draw.hdr.hwndFrom;
    wchar_t cls[32]{};
    GetClassNameW(control, cls, static_cast<int>(std::size(cls)));
    if (_wcsicmp(cls, WC_BUTTONW) != 0) return false;
    const auto style = GetWindowLongPtrW(control, GWL_STYLE);
    const auto type = style & BS_TYPEMASK;
    const bool pushlike = (style & BS_PUSHLIKE) != 0;
    const bool checkbox = (type == BS_AUTOCHECKBOX || type == BS_CHECKBOX) && !pushlike;
    const bool push = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON ||
                      ((type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTORADIOBUTTON) && pushlike);
    if (!checkbox && !push) return false;

    const auto u = [dpi](int v) { return MulDiv(v, dpi, 96); };
    const bool disabled = (draw.uItemState & CDIS_DISABLED) != 0 || !IsWindowEnabled(control);
    const bool hot = !disabled && (draw.uItemState & CDIS_HOT) != 0;
    const bool pressed = !disabled && (draw.uItemState & CDIS_SELECTED) != 0;
    const bool checked = (type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTORADIOBUTTON) &&
                         SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool focused = GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const bool is_active = !disabled && (active || (pushlike && checked));
    const bool is_primary = !disabled && primary;

    wchar_t label[256]{};
    GetWindowTextW(control, label, static_cast<int>(std::size(label)));
    RECT r{};
    GetClientRect(control, &r);

    const int saved = SaveDC(draw.hdc);
    if (font) SelectObject(draw.hdc, font);
    SelectObject(draw.hdc, GetStockObject(DC_BRUSH));
    SelectObject(draw.hdc, GetStockObject(DC_PEN));
    SetBkMode(draw.hdc, TRANSPARENT);

    SetDCBrushColor(draw.hdc, to_colorref(surface_bg));
    FillRect(draw.hdc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    const auto round_box = [&](RECT box_r, int radius, D2D1_COLOR_F fill, D2D1_COLOR_F border) {
        SetDCBrushColor(draw.hdc, to_colorref(fill));
        SetDCPenColor(draw.hdc, to_colorref(border));
        RoundRect(draw.hdc, box_r.left, box_r.top, box_r.right, box_r.bottom, radius * 2, radius * 2);
    };

    const auto ink = disabled ? theme.ink_muted : theme.ink_primary;
    if (checkbox) {
        const int sz = u(15);
        const LONG top = (r.bottom - sz) / 2;
        const RECT box_r{0, top, sz, top + sz};
        round_box(box_r, u(4),
                  checked ? (disabled ? theme.ink_muted : theme.accent)
                          : (pressed || hot ? theme.control_hover : theme.input_bg),
                  checked || hot || focused ? theme.accent : theme.border_strong);
        if (checked) {
            const POINT pts[]{{u(3), top + u(7)}, {u(6), top + u(11)}, {u(12), top + u(4)}};
            const auto pen = CreatePen(PS_SOLID, std::max(1, u(2)), to_colorref(theme.on_accent));
            if (pen) {
                const auto old = SelectObject(draw.hdc, pen);
                Polyline(draw.hdc, pts, 3);
                SelectObject(draw.hdc, old);
                DeleteObject(pen);
            }
        }
        RECT txt = r;
        txt.left = u(20);
        SetTextColor(draw.hdc, to_colorref(ink));
        DrawTextW(draw.hdc, label, -1, &txt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (focused) {
            InflateRect(&txt, 0, -u(2));
            DrawFocusRect(draw.hdc, &txt);
        }
    } else {
        const auto fill = is_primary ? (pressed ? theme.accent_bottom : theme.accent_top)
                        : is_active ? theme.active_soft_fill
                        : disabled ? surface_bg
                        : pressed ? theme.active_soft_fill
                        : hot ? theme.control_hover
                        : theme.control_bg;
        const auto border = focused || hot || is_active ? theme.accent
                          : is_primary ? fill
                          : theme.border_strong;
        const auto txt_color = is_primary ? theme.on_accent
                             : is_active ? theme.accent
                             : ink;
        round_box(r, u(6), fill, border);
        SetTextColor(draw.hdc, to_colorref(txt_color));
        DrawTextW(draw.hdc, label, -1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (focused) {
            RECT focus_r = r;
            InflateRect(&focus_r, -u(3), -u(3));
            DrawFocusRect(draw.hdc, &focus_r);
        }
    }
    RestoreDC(draw.hdc, saved);
    return true;
}

} // namespace wsnip::win
