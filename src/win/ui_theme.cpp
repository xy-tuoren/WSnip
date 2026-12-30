#include "win/ui_theme.hpp"
#include "win/screen.hpp"

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <deque>
#include <dwmapi.h>
#include <iterator>
#include <string>
#include <utility>
#include <uxtheme.h>
#include <vector>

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

constexpr UINT_PTR modern_control_subclass_id = 0x57535549u; // 'WSUI'
constexpr UINT_PTR modern_dialog_subclass_id = 0x5753444Cu;  // 'WSDL'
constexpr UINT_PTR themed_menu_subclass_id = 0x57534D4Eu;    // 'WSMN'
constexpr uint32_t themed_menu_magic = 0x57534D4Eu;
constexpr UINT modern_theme_sync_msg = WM_APP + 0x170;

D2D1_COLOR_F blend(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float alpha) {
    c.a = std::clamp(alpha, 0.0f, 1.0f);
    return c;
}

D2D1_COLOR_F composite_over(D2D1_COLOR_F fg, D2D1_COLOR_F bg) {
    const float a = std::clamp(fg.a, 0.0f, 1.0f);
    return {
        fg.r * a + bg.r * (1.0f - a),
        fg.g * a + bg.g * (1.0f - a),
        fg.b * a + bg.b * (1.0f - a),
        1.0f,
    };
}

D2D1_COLOR_F sys_d2d_color(int index) {
    const auto value = GetSysColor(index);
    return D2D1::ColorF(GetRValue(value) / 255.0f, GetGValue(value) / 255.0f, GetBValue(value) / 255.0f);
}

ComPtr<ID2D1LinearGradientBrush> vertical_gradient(ID2D1RenderTarget& target, D2D1_RECT_F bounds, D2D1_COLOR_F top, D2D1_COLOR_F bottom) {
    D2D1_GRADIENT_STOP stops[2]{{0.0f, top}, {1.0f, bottom}};
    ComPtr<ID2D1GradientStopCollection> collection;
    if (FAILED(target.CreateGradientStopCollection(stops, 2, &collection))) return {};
    ComPtr<ID2D1LinearGradientBrush> brush;
    const auto props = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(bounds.left, bounds.top),
        D2D1::Point2F(bounds.left, bounds.bottom));
    if (FAILED(target.CreateLinearGradientBrush(props, collection.Get(), &brush))) return {};
    return brush;
}

ComPtr<ID2D1LinearGradientBrush> vertical_gradient(ID2D1RenderTarget& target, Rect bounds, D2D1_COLOR_F top, D2D1_COLOR_F bottom) {
    return vertical_gradient(target, box(bounds), top, bottom);
}

bool class_is(HWND control, const wchar_t* type) {
    wchar_t name[40]{};
    GetClassNameW(control, name, static_cast<int>(std::size(name)));
    return _wcsicmp(name, type) == 0;
}

bool focus_visible(HWND control) {
    return GetFocus() == control && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
}

void draw_top_specular(ID2D1RenderTarget& target, ID2D1SolidColorBrush* brush, D2D1_RECT_F rect_f,
                       float radius, D2D1_COLOR_F spec_color, float scale) {
    const float h = rect_f.bottom - rect_f.top;
    if (h <= 4.0f || !brush) return;
    const float clip_h = std::min(std::max(3.0f * scale, radius * 0.75f), h * 0.42f);
    target.PushAxisAlignedClip(D2D1::RectF(rect_f.left, rect_f.top, rect_f.right, rect_f.top + clip_h),
                               D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const D2D1_RECT_F inner = D2D1::RectF(rect_f.left + 0.75f, rect_f.top + 0.75f,
                                          rect_f.right - 0.75f, rect_f.bottom - 0.75f);
    const float ir = std::max(1.0f, radius - 0.75f);
    brush->SetColor(spec_color);
    target.DrawRoundedRectangle(D2D1::RoundedRect(inner, ir, ir), brush, std::max(1.0f, 1.0f * scale));
    target.PopAxisAlignedClip();
}

void draw_focus_outline(ID2D1RenderTarget& target, ID2D1SolidColorBrush* brush, D2D1_RECT_F rect_f,
                        float radius, const UiTheme& theme, float scale) {
    if (!brush) return;
    const D2D1_RECT_F ring = D2D1::RectF(rect_f.left + 1.0f, rect_f.top + 1.0f,
                                         rect_f.right - 1.0f, rect_f.bottom - 1.0f);
    brush->SetColor(with_alpha(theme.accent, 0.85f));
    target.DrawRoundedRectangle(D2D1::RoundedRect(ring, std::max(1.0f, radius - 0.5f), std::max(1.0f, radius - 0.5f)),
                                brush, std::max(1.5f, 1.5f * scale));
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
        t.porcelain_top = t.surface == SurfaceStyle::Classic ? color(0xff272c36)
                        : t.surface == SurfaceStyle::Frosted ? color(0xeb262b36) : color(0xd9242a38);
        t.porcelain_bottom = t.surface == SurfaceStyle::Classic ? color(0xff1c2028)
                           : t.surface == SurfaceStyle::Frosted ? color(0xeb1b1f29) : color(0xd9181d28);
        t.porcelain_specular = t.surface == SurfaceStyle::Glass ? color(0x3dffffff) : color(0x20ffffff);
        t.hover_fill = color(0x1affffff);
        t.active_soft_fill = color(0x334790ff);
        t.border_hairline = t.surface == SurfaceStyle::Glass ? color(0x34ffffff) : color(0x18ffffff);
        t.border_strong = t.surface == SurfaceStyle::Glass ? color(0x46ffffff) : color(0x28ffffff);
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
        t.canvas_bg = t.surface == SurfaceStyle::Glass ? color(0xfff4f7fc) : color(0xfff3f5f9);
        t.bar_bg = t.surface == SurfaceStyle::Classic ? color(0xfffafbfd)
                 : t.surface == SurfaceStyle::Frosted ? color(0xeaf8fafd) : color(0xdbf6f9ff);
        t.card_bg = t.surface == SurfaceStyle::Classic ? color(0xffffffff)
                  : t.surface == SurfaceStyle::Frosted ? color(0xebffffff) : color(0xdcffffff);
        t.control_bg = color(0xfffbfcfe);
        t.control_hover = color(0xffeff2f8);
        t.seg_track_bg = color(0xffe9edf4);
        t.seg_active_bg = color(0xffffffff);
        t.switch_off_bg = color(0xffd4dbe5);
        t.input_bg = color(0xffffffff);
        t.porcelain_top = t.surface == SurfaceStyle::Classic ? color(0xffffffff)
                        : t.surface == SurfaceStyle::Frosted ? color(0xf0ffffff) : color(0xe2ffffff);
        t.porcelain_bottom = t.surface == SurfaceStyle::Classic ? color(0xfff4f7fb)
                           : t.surface == SurfaceStyle::Frosted ? color(0xecf2f6fb) : color(0xdcf0f5fc);
        t.porcelain_specular = color(0xf2ffffff);
        t.hover_fill = color(0x100f1c38);
        t.active_soft_fill = color(0x210c6ef3);
        t.border_hairline = color(0x180f1a2e);
        t.border_strong = color(0x280f1a2e);
        t.divider = color(0x110f1a2e);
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
    // A window card can span a Direct2D background and several opaque GDI child windows.
    // Resolve its tint once so the children and the area between them use the same color.
    t.card_bg = composite_over(t.card_bg, t.canvas_bg);
    return t;
}

D2D1_COLOR_F UiTheme::opaque_bar() const {
    return composite_over(bar_bg, canvas_bg);
}

UiTheme UiTheme::result(Appearance appearance, SurfaceStyle style) {
    auto theme = load(appearance, style);
    if (theme.dark && theme.surface == SurfaceStyle::Classic) {
        theme.canvas_bg = color(0xff181b23);
        theme.card_bg = theme.control_bg;
    }
    return theme;
}

int integrated_top_inset(int dpi) {
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

LRESULT integrated_client(HWND window, WPARAM wp, LPARAM lp) {
    // NCCALCSIZE_PARAMS begins with the same RECT as the simple form of the message.
    auto& client = *reinterpret_cast<RECT*>(lp);
    const auto top = client.top;
    const auto result = DefWindowProcW(window, WM_NCCALCSIZE, wp, lp);
    if (IsZoomed(window) || IsIconic(window)) return result;
    client.top = std::min(top + 1L, client.bottom);
    return 0;
}

LRESULT integrated_hit_test(HWND window, LPARAM lp, int header_height, int dpi) {
    const auto hit = DefWindowProcW(window, WM_NCHITTEST, 0, lp);
    if (hit != HTCLIENT) return hit;
    POINT pt{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
    if (!ScreenToClient(window, &pt) || pt.y >= header_height) return hit;
    if (!IsZoomed(window) && pt.y < MulDiv(5, dpi, 96)) {
        RECT client{};
        GetClientRect(window, &client);
        if (pt.x < integrated_top_inset(dpi)) return HTTOPLEFT;
        if (pt.x >= client.right - integrated_top_inset(dpi)) return HTTOPRIGHT;
        return HTTOP;
    }
    return ChildWindowFromPointEx(window, pt, CWP_SKIPINVISIBLE | CWP_SKIPTRANSPARENT) == window ? HTCAPTION : HTCLIENT;
}

void UiControlPainter::reset() {
    round_stroke_.Reset();
    brush_.Reset();
    target_.Reset();
    owned_factory_.Reset();
}

ID2D1DCRenderTarget* UiControlPainter::begin(HDC dc, RECT bounds, ID2D1Factory* external_factory) {
    if (!dc || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return nullptr;
    ID2D1Factory* factory = external_factory;
    if (!factory) {
        if (!owned_factory_) {
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, owned_factory_.GetAddressOf()))) return nullptr;
        }
        factory = owned_factory_.Get();
    }
    if (!target_) {
        const auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(factory->CreateDCRenderTarget(&props, &target_))) return nullptr;
        target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    }
    if (!round_stroke_) {
        D2D1_STROKE_STYLE_PROPERTIES stroke_props = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
        factory->CreateStrokeStyle(&stroke_props, nullptr, 0, &round_stroke_);
    }
    if (FAILED(target_->BindDC(dc, &bounds))) {
        brush_.Reset();
        target_.Reset();
        return nullptr;
    }
    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    return target_.Get();
}

ID2D1SolidColorBrush* UiControlPainter::brush(D2D1_COLOR_F fill) {
    if (!target_) return nullptr;
    if (!brush_) target_->CreateSolidColorBrush(fill, &brush_);
    else brush_->SetColor(fill);
    return brush_.Get();
}

ID2D1StrokeStyle* UiControlPainter::round_stroke() { return round_stroke_.Get(); }

void UiControlPainter::end() {
    if (!target_) return;
    if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
        brush_.Reset();
        target_.Reset();
    }
}

void apply_window_chrome(HWND window, Appearance appearance, SurfaceStyle style, SurfaceRole role, bool small_corners) {
    if (!window) return;
    thread_local HWND active_chrome{};
    if (active_chrome == window) return;
    struct ChromeGuard {
        HWND& slot;
        HWND prev;
        ~ChromeGuard() { slot = prev; }
    } guard{active_chrome, active_chrome};
    active_chrome = window;

    const auto theme = UiTheme::load(appearance, style);
    const BOOL dark = theme.dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(window, dwm_attr_immersive_dark, &dark, sizeof(dark)))) {
        constexpr DWORD dwm_attr_immersive_dark_legacy = 19;
        DwmSetWindowAttribute(window, dwm_attr_immersive_dark_legacy, &dark, sizeof(dark));
    }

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
    } else if (IsWindowVisible(window) && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION)) {
        // Windows 10 DWM ignores live DWMWA_USE_IMMERSIVE_DARK_MODE flips on an active window
        // until the non-client activation state cycles.
        const bool active = GetActiveWindow() == window;
        SendMessageW(window, WM_NCACTIVATE, active ? FALSE : TRUE, 0);
        SendMessageW(window, WM_NCACTIVATE, active ? TRUE : FALSE, 0);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

void apply_dark_scrollbars(HWND control, Appearance appearance, SurfaceStyle style) {
    apply_dark_scrollbars(control, UiTheme::load(appearance, style));
}

void apply_dark_scrollbars(HWND control, const UiTheme& theme) {
    if (!control || !IsWindow(control)) return;
    thread_local HWND active_theme_target{};
    if (active_theme_target == control) return;
    struct ThemeGuard {
        HWND& slot;
        HWND prev;
        ~ThemeGuard() { slot = prev; }
    } guard{active_theme_target, active_theme_target};
    active_theme_target = control;

    const wchar_t* theme_name = (!theme.contrast && theme.dark) ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(control, theme_name, nullptr);
    if (class_is(control, WC_COMBOBOXW)) {
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (GetComboBoxInfo(control, &info) && info.hwndList) {
            SetWindowTheme(info.hwndList, theme_name, nullptr);
        }
    }
}

void paint_porcelain_panel(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale, bool draw_shadow) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const float cr = std::min(radius, std::min(bounds.width(), bounds.height()) * 0.5f);

    if (draw_shadow && !theme.contrast) {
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

    // Frozen captures can be almost black or white. Back only the rounded glass surface,
    // keeping its corners transparent and its highlight independent of the captured pixels.
    if (theme.surface == SurfaceStyle::Glass)
        target.FillRoundedRectangle(rounded, pen.brush(color(theme.dark ? 0xa80a0d14 : 0xc4f5f7fc)));
    if (const auto grad = vertical_gradient(target, bounds, theme.porcelain_top, theme.porcelain_bottom)) {
        target.FillRoundedRectangle(rounded, grad.Get());
    } else {
        target.FillRoundedRectangle(rounded, pen.brush(theme.card_bg));
    }

    draw_top_specular(target, pen.brush(theme.porcelain_specular), rect_f, cr, theme.porcelain_specular, scale);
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

    draw_top_specular(target, pen.brush(color(0xffffffff)), r, cr,
                      with_alpha(color(0xffffffff), pressed ? 0.10f : (hovered ? 0.30f : 0.24f)), scale);

    const D2D1_RECT_F edge = D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f);
    target.DrawRoundedRectangle(D2D1::RoundedRect(edge, std::max(1.0f, cr - 0.5f), std::max(1.0f, cr - 0.5f)),
                                pen.brush(with_alpha(color(0xff000000), theme.dark ? 0.34f : 0.14f)),
                                std::max(0.75f, 0.75f * scale));
}

void paint_surface_card(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale) {
    if (bounds.empty()) return;
    auto& target = pen.target();
    const float cr = std::min(radius, std::min(bounds.width(), bounds.height()) * 0.5f);
    if (!theme.contrast && !theme.dark) {
        const D2D1_RECT_F shadow = D2D1::RectF(bounds.left + 0.5f, bounds.top + 1.5f * scale,
                                               bounds.right - 0.5f, bounds.bottom + 1.5f * scale);
        target.FillRoundedRectangle(D2D1::RoundedRect(shadow, cr, cr), pen.brush(color(0x0d0f1a2e)));
    }
    const D2D1_RECT_F r = D2D1::RectF(bounds.left + 0.5f, bounds.top + 0.5f, bounds.right - 0.5f, bounds.bottom - 0.5f);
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

    const float pad = std::max(2.0f, 2.5f * scale);
    const float diameter = std::max(4.0f, (track.bottom - track.top) - pad * 2.0f);
    const float knob_r = diameter * 0.5f;
    const float cx = on ? (track.right - pad - knob_r) : (track.left + pad + knob_r);
    const float cy = (track.top + track.bottom) * 0.5f;
    if (!theme.contrast) {
        target.FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 0.8f * scale), knob_r, knob_r),
                           pen.brush(color(0x3a000000)));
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

void draw_ui_glyph(ID2D1RenderTarget& target, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* stroke,
                   UiGlyph glyph, D2D1_RECT_F b, D2D1_COLOR_F ink, float sw) {
    if (glyph == UiGlyph::None || !brush) return;
    const float w = b.right - b.left, h = b.bottom - b.top;
    if (w <= 2.0f || h <= 2.0f) return;
    const float cx = (b.left + b.right) * 0.5f;
    const float cy = (b.top + b.bottom) * 0.5f;
    const float u = std::min(w, h);
    const auto pt = [&](float nx, float ny) {
        return D2D1::Point2F(cx + (nx - 0.5f) * u, cy + (ny - 0.5f) * u);
    };
    brush->SetColor(ink);

    switch (glyph) {
    case UiGlyph::Moon:
    case UiGlyph::Pin:
    case UiGlyph::PinFilled: {
        ComPtr<ID2D1Factory> factory;
        target.GetFactory(&factory);
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (!factory || FAILED(factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) break;
        if (glyph == UiGlyph::Moon) {
            sink->BeginFigure(pt(0.43f, 0.11f), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(pt(0.89f, 0.57f), {0.40f * u, 0.40f * u}, 0,
                                         D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
            sink->AddBezier(D2D1::BezierSegment(pt(0.57f, 0.71f), pt(0.29f, 0.43f), pt(0.43f, 0.11f)));
        } else {
            sink->BeginFigure(pt(0.313f, 0.1f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(pt(0.313f, 0.38f));
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pt(0.16f, 0.45f), pt(0.15f, 0.64f)));
            sink->AddLine(pt(0.85f, 0.64f));
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pt(0.84f, 0.45f), pt(0.687f, 0.38f)));
            sink->AddLine(pt(0.687f, 0.1f));
            target.DrawLine(pt(0.23f, 0.1f), pt(0.77f, 0.1f), brush, sw, stroke);
            target.DrawLine(pt(0.50f, 0.64f), pt(0.50f, 0.92f), brush, sw, stroke);
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) {
            if (glyph == UiGlyph::PinFilled) target.FillGeometry(path.Get(), brush);
            target.DrawGeometry(path.Get(), brush, sw, stroke);
        }
        break;
    }
    case UiGlyph::SystemTheme: {
        const auto rim = D2D1::Ellipse(D2D1::Point2F(cx, cy), u * .42f, u * .42f);
        target.DrawEllipse(rim, brush, sw);
        target.PushAxisAlignedClip({b.left, b.top, cx, b.bottom}, D2D1_ANTIALIAS_MODE_ALIASED);
        target.FillEllipse(rim, brush);
        target.PopAxisAlignedClip();
        break;
    }
    case UiGlyph::Eye:
    case UiGlyph::EyeOff: {
        ComPtr<ID2D1Factory> factory;
        target.GetFactory(&factory);
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (!factory || FAILED(factory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) break;
        sink->BeginFigure(pt(.04f, .5f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddBezier(D2D1::BezierSegment(pt(.28f, .08f), pt(.72f, .08f), pt(.96f, .5f)));
        sink->AddBezier(D2D1::BezierSegment(pt(.72f, .92f), pt(.28f, .92f), pt(.04f, .5f)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) target.DrawGeometry(path.Get(), brush, sw, stroke);
        target.DrawEllipse(D2D1::Ellipse({cx, cy}, .14f * u, .14f * u), brush, sw);
        if (glyph == UiGlyph::EyeOff) target.DrawLine(pt(.14f, .1f), pt(.86f, .9f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Clipboard:
        target.DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - u * .32f, cy - u * .31f,
                                    cx + u * .32f, cy + u * .42f), .10f * u, .10f * u), brush, sw);
        target.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - u * .16f, cy - u * .42f,
                                    cx + u * .16f, cy - u * .22f), .05f * u, .05f * u), brush);
        target.DrawLine(pt(.35f, .47f), pt(.65f, .47f), brush, sw, stroke);
        target.DrawLine(pt(.35f, .66f), pt(.58f, .66f), brush, sw, stroke);
        break;
    case UiGlyph::Braces:
        for (const float side : {-1.f, 1.f}) {
            const auto point = [&](float x, float y) { return pt(.5f + side * x, y); };
            target.DrawLine(point(.13f, .12f), point(.25f, .2f), brush, sw, stroke);
            target.DrawLine(point(.25f, .2f), point(.25f, .4f), brush, sw, stroke);
            target.DrawLine(point(.25f, .4f), point(.37f, .5f), brush, sw, stroke);
            target.DrawLine(point(.37f, .5f), point(.25f, .6f), brush, sw, stroke);
            target.DrawLine(point(.25f, .6f), point(.25f, .8f), brush, sw, stroke);
            target.DrawLine(point(.25f, .8f), point(.13f, .88f), brush, sw, stroke);
        }
        break;
    case UiGlyph::Globe:
        target.DrawEllipse(D2D1::Ellipse({cx, cy}, u * .40f, u * .40f), brush, sw);
        target.DrawEllipse(D2D1::Ellipse({cx, cy}, u * .17f, u * .40f), brush, sw);
        target.DrawLine(pt(.12f, .39f), pt(.88f, .39f), brush, sw);
        target.DrawLine(pt(.12f, .61f), pt(.88f, .61f), brush, sw);
        break;
    case UiGlyph::Help:
        target.DrawEllipse(D2D1::Ellipse({cx, cy}, u * .40f, u * .40f), brush, sw);
        target.DrawLine(pt(.40f, .36f), pt(.47f, .29f), brush, sw, stroke);
        target.DrawLine(pt(.47f, .29f), pt(.58f, .31f), brush, sw, stroke);
        target.DrawLine(pt(.58f, .31f), pt(.61f, .42f), brush, sw, stroke);
        target.DrawLine(pt(.61f, .42f), pt(.50f, .53f), brush, sw, stroke);
        target.DrawLine(pt(.50f, .53f), pt(.50f, .56f), brush, sw, stroke);
        target.FillEllipse(D2D1::Ellipse(pt(.50f, .69f), sw * .55f, sw * .55f), brush);
        break;
    case UiGlyph::Sun: {
        target.DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), u * 0.21f, u * 0.21f), brush, sw);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * 0.78539816f;
            const float ca = std::cos(a), sa = std::sin(a);
            target.DrawLine(D2D1::Point2F(cx + ca * u * 0.33f, cy + sa * u * 0.33f),
                            D2D1::Point2F(cx + ca * u * 0.44f, cy + sa * u * 0.44f), brush, sw, stroke);
        }
        break;
    }
    case UiGlyph::History: {
        target.DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), u * 0.36f, u * 0.36f), brush, sw);
        target.DrawLine(pt(0.50f, 0.28f), pt(0.50f, 0.52f), brush, sw, stroke);
        target.DrawLine(pt(0.50f, 0.52f), pt(0.68f, 0.62f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Book: {
        const auto r = D2D1::RectF(pt(0.18f, 0.16f).x, pt(0.18f, 0.16f).y, pt(0.82f, 0.84f).x, pt(0.82f, 0.84f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(r, u * 0.10f, u * 0.10f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.18f), pt(0.36f, 0.82f), brush, sw * 0.9f, stroke);
        target.DrawLine(pt(0.48f, 0.38f), pt(0.70f, 0.38f), brush, sw * 0.9f, stroke);
        target.DrawLine(pt(0.48f, 0.56f), pt(0.66f, 0.56f), brush, sw * 0.9f, stroke);
        break;
    }
    case UiGlyph::Swap: {
        target.DrawLine(pt(0.18f, 0.34f), pt(0.82f, 0.34f), brush, sw, stroke);
        target.DrawLine(pt(0.64f, 0.18f), pt(0.82f, 0.34f), brush, sw, stroke);
        target.DrawLine(pt(0.64f, 0.50f), pt(0.82f, 0.34f), brush, sw, stroke);
        target.DrawLine(pt(0.82f, 0.66f), pt(0.18f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.50f), pt(0.18f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.82f), pt(0.18f, 0.66f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Play: {
        target.DrawLine(pt(0.30f, 0.20f), pt(0.78f, 0.50f), brush, sw * 1.15f, stroke);
        target.DrawLine(pt(0.78f, 0.50f), pt(0.30f, 0.80f), brush, sw * 1.15f, stroke);
        target.DrawLine(pt(0.30f, 0.80f), pt(0.30f, 0.20f), brush, sw * 1.15f, stroke);
        break;
    }
    case UiGlyph::Pause: {
        target.DrawLine(pt(0.35f, 0.20f), pt(0.35f, 0.80f), brush, sw * 1.4f, stroke);
        target.DrawLine(pt(0.65f, 0.20f), pt(0.65f, 0.80f), brush, sw * 1.4f, stroke);
        break;
    }
    case UiGlyph::Stop: {
        const auto first = pt(0.23f, 0.23f), last = pt(0.77f, 0.77f);
        target.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(first.x, first.y, last.x, last.y), sw, sw), brush);
        break;
    }
    case UiGlyph::StepBack: {
        target.DrawLine(pt(0.24f, 0.22f), pt(0.24f, 0.78f), brush, sw, stroke);
        target.DrawLine(pt(0.74f, 0.22f), pt(0.38f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.38f, 0.50f), pt(0.74f, 0.78f), brush, sw, stroke);
        break;
    }
    case UiGlyph::StepForward: {
        target.DrawLine(pt(0.76f, 0.22f), pt(0.76f, 0.78f), brush, sw, stroke);
        target.DrawLine(pt(0.26f, 0.22f), pt(0.62f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.62f, 0.50f), pt(0.26f, 0.78f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Undo: {
        target.DrawLine(pt(0.34f, 0.24f), pt(0.18f, 0.40f), brush, sw, stroke);
        target.DrawLine(pt(0.18f, 0.40f), pt(0.34f, 0.56f), brush, sw, stroke);
        target.DrawLine(pt(0.20f, 0.40f), pt(0.66f, 0.40f), brush, sw, stroke);
        target.DrawLine(pt(0.66f, 0.40f), pt(0.78f, 0.52f), brush, sw, stroke);
        target.DrawLine(pt(0.78f, 0.52f), pt(0.78f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.78f, 0.66f), pt(0.64f, 0.76f), brush, sw, stroke);
        target.DrawLine(pt(0.64f, 0.76f), pt(0.38f, 0.76f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Redo: {
        target.DrawLine(pt(0.66f, 0.24f), pt(0.82f, 0.40f), brush, sw, stroke);
        target.DrawLine(pt(0.82f, 0.40f), pt(0.66f, 0.56f), brush, sw, stroke);
        target.DrawLine(pt(0.80f, 0.40f), pt(0.34f, 0.40f), brush, sw, stroke);
        target.DrawLine(pt(0.34f, 0.40f), pt(0.22f, 0.52f), brush, sw, stroke);
        target.DrawLine(pt(0.22f, 0.52f), pt(0.22f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.22f, 0.66f), pt(0.36f, 0.76f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.76f), pt(0.62f, 0.76f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Split: {
        target.DrawLine(pt(0.50f, 0.14f), pt(0.50f, 0.86f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.30f), pt(0.34f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.34f, 0.50f), pt(0.16f, 0.70f), brush, sw, stroke);
        target.DrawLine(pt(0.84f, 0.30f), pt(0.66f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.66f, 0.50f), pt(0.84f, 0.70f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Trash: {
        target.DrawLine(pt(0.20f, 0.28f), pt(0.80f, 0.28f), brush, sw, stroke);
        target.DrawLine(pt(0.38f, 0.18f), pt(0.62f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.28f, 0.28f), pt(0.32f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.32f, 0.82f), pt(0.68f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.68f, 0.82f), pt(0.72f, 0.28f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Crop: {
        target.DrawLine(pt(0.30f, 0.16f), pt(0.30f, 0.70f), brush, sw, stroke);
        target.DrawLine(pt(0.30f, 0.70f), pt(0.84f, 0.70f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.30f), pt(0.70f, 0.30f), brush, sw, stroke);
        target.DrawLine(pt(0.70f, 0.30f), pt(0.70f, 0.84f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Camera: {
        const auto body = D2D1::RectF(pt(0.14f, 0.28f).x, pt(0.14f, 0.28f).y, pt(0.86f, 0.80f).x, pt(0.86f, 0.80f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(body, u * 0.12f, u * 0.12f), brush, sw, stroke);
        target.DrawEllipse(D2D1::Ellipse(pt(0.50f, 0.54f), u * 0.14f, u * 0.14f), brush, sw);
        target.DrawLine(pt(0.36f, 0.28f), pt(0.42f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.42f, 0.18f), pt(0.58f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.58f, 0.18f), pt(0.64f, 0.28f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Copy: {
        const auto back = D2D1::RectF(pt(0.32f, 0.16f).x, pt(0.32f, 0.16f).y, pt(0.82f, 0.68f).x, pt(0.82f, 0.68f).y);
        const auto front = D2D1::RectF(pt(0.18f, 0.32f).x, pt(0.18f, 0.32f).y, pt(0.68f, 0.84f).x, pt(0.68f, 0.84f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(back, u * 0.08f, u * 0.08f), brush, sw, stroke);
        target.DrawRoundedRectangle(D2D1::RoundedRect(front, u * 0.08f, u * 0.08f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Save: {
        const auto body = D2D1::RectF(pt(0.18f, 0.18f).x, pt(0.18f, 0.18f).y, pt(0.82f, 0.82f).x, pt(0.82f, 0.82f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(body, u * 0.10f, u * 0.10f), brush, sw, stroke);
        target.DrawLine(pt(0.50f, 0.28f), pt(0.50f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.52f), pt(0.50f, 0.66f), brush, sw, stroke);
        target.DrawLine(pt(0.64f, 0.52f), pt(0.50f, 0.66f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Settings:
    case UiGlyph::Sliders: {
        for (float row : {0.26f, 0.50f, 0.74f})
            target.DrawLine(pt(0.16f, row), pt(0.84f, row), brush, sw, stroke);
        target.FillEllipse(D2D1::Ellipse(pt(0.36f, 0.26f), u * 0.08f, u * 0.08f), brush);
        target.FillEllipse(D2D1::Ellipse(pt(0.64f, 0.50f), u * 0.08f, u * 0.08f), brush);
        target.FillEllipse(D2D1::Ellipse(pt(0.42f, 0.74f), u * 0.08f, u * 0.08f), brush);
        break;
    }
    case UiGlyph::Keyboard: {
        const auto kb = D2D1::RectF(pt(0.12f, 0.24f).x, pt(0.12f, 0.24f).y, pt(0.88f, 0.76f).x, pt(0.88f, 0.76f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(kb, u * 0.10f, u * 0.10f), brush, sw, stroke);
        for (float kx : {0.28f, 0.44f, 0.60f, 0.74f})
            target.FillEllipse(D2D1::Ellipse(pt(kx, 0.42f), u * 0.04f, u * 0.04f), brush);
        target.DrawLine(pt(0.32f, 0.62f), pt(0.68f, 0.62f), brush, sw, stroke);
        break;
    }
    case UiGlyph::ScanText: {
        target.DrawLine(pt(0.16f, 0.34f), pt(0.16f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.18f), pt(0.32f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.84f, 0.34f), pt(0.84f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.84f, 0.18f), pt(0.68f, 0.18f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.66f), pt(0.16f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.82f), pt(0.32f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.84f, 0.66f), pt(0.84f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.84f, 0.82f), pt(0.68f, 0.82f), brush, sw, stroke);
        target.DrawLine(pt(0.30f, 0.42f), pt(0.70f, 0.42f), brush, sw, stroke);
        target.DrawLine(pt(0.30f, 0.58f), pt(0.58f, 0.58f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Processor: {
        const auto body = D2D1::RectF(pt(0.22f, 0.22f).x, pt(0.22f, 0.22f).y, pt(0.78f, 0.78f).x, pt(0.78f, 0.78f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(body, u * 0.075f, u * 0.075f), brush, sw, stroke);
        target.FillRectangle(D2D1::RectF(cx - 0.10f * u, cy - 0.10f * u, cx + 0.10f * u, cy + 0.10f * u), brush);
        for (const float t : {0.35f, 0.65f}) {
            target.DrawLine(pt(t, 0.09f), pt(t, 0.22f), brush, sw, stroke);
            target.DrawLine(pt(t, 0.78f), pt(t, 0.91f), brush, sw, stroke);
            target.DrawLine(pt(0.09f, t), pt(0.22f, t), brush, sw, stroke);
            target.DrawLine(pt(0.78f, t), pt(0.91f, t), brush, sw, stroke);
        }
        break;
    }
    case UiGlyph::Sparkle: {
        target.DrawLine(pt(0.50f, 0.14f), pt(0.50f, 0.86f), brush, sw, stroke);
        target.DrawLine(pt(0.14f, 0.50f), pt(0.86f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.28f, 0.28f), pt(0.72f, 0.72f), brush, sw * 0.85f, stroke);
        target.DrawLine(pt(0.72f, 0.28f), pt(0.28f, 0.72f), brush, sw * 0.85f, stroke);
        break;
    }
    case UiGlyph::Reset:
    case UiGlyph::Refresh: {
        target.DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), u * 0.30f, u * 0.30f), brush, sw);
        target.DrawLine(pt(0.68f, 0.18f), pt(0.80f, 0.34f), brush, sw, stroke);
        target.DrawLine(pt(0.60f, 0.34f), pt(0.80f, 0.34f), brush, sw, stroke);
        break;
    }
    case UiGlyph::VolumeOn:
    case UiGlyph::VolumeOff: {
        target.DrawLine(pt(0.20f, 0.40f), pt(0.36f, 0.40f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.40f), pt(0.56f, 0.24f), brush, sw, stroke);
        target.DrawLine(pt(0.56f, 0.24f), pt(0.56f, 0.76f), brush, sw, stroke);
        target.DrawLine(pt(0.56f, 0.76f), pt(0.36f, 0.60f), brush, sw, stroke);
        target.DrawLine(pt(0.36f, 0.60f), pt(0.20f, 0.60f), brush, sw, stroke);
        target.DrawLine(pt(0.20f, 0.60f), pt(0.20f, 0.40f), brush, sw, stroke);
        if (glyph == UiGlyph::VolumeOn) {
            target.DrawLine(pt(0.70f, 0.36f), pt(0.76f, 0.50f), brush, sw, stroke);
            target.DrawLine(pt(0.76f, 0.50f), pt(0.70f, 0.64f), brush, sw, stroke);
        } else {
            target.DrawLine(pt(0.68f, 0.38f), pt(0.84f, 0.62f), brush, sw, stroke);
            target.DrawLine(pt(0.84f, 0.38f), pt(0.68f, 0.62f), brush, sw, stroke);
        }
        break;
    }
    case UiGlyph::Plus:
        target.DrawLine(pt(0.22f, 0.50f), pt(0.78f, 0.50f), brush, sw, stroke);
        target.DrawLine(pt(0.50f, 0.22f), pt(0.50f, 0.78f), brush, sw, stroke);
        break;
    case UiGlyph::Minus:
        target.DrawLine(pt(0.22f, 0.50f), pt(0.78f, 0.50f), brush, sw, stroke);
        break;
    case UiGlyph::ArrowUp:
        target.DrawLine(pt(0.50f, 0.78f), pt(0.50f, 0.22f), brush, sw, stroke);
        target.DrawLine(pt(0.28f, 0.44f), pt(0.50f, 0.22f), brush, sw, stroke);
        target.DrawLine(pt(0.72f, 0.44f), pt(0.50f, 0.22f), brush, sw, stroke);
        break;
    case UiGlyph::ArrowDown:
        target.DrawLine(pt(0.50f, 0.22f), pt(0.50f, 0.78f), brush, sw, stroke);
        target.DrawLine(pt(0.28f, 0.56f), pt(0.50f, 0.78f), brush, sw, stroke);
        target.DrawLine(pt(0.72f, 0.56f), pt(0.50f, 0.78f), brush, sw, stroke);
        break;
    case UiGlyph::Check:
        target.DrawLine(pt(0.20f, 0.52f), pt(0.42f, 0.74f), brush, sw * 1.1f, stroke);
        target.DrawLine(pt(0.42f, 0.74f), pt(0.82f, 0.28f), brush, sw * 1.1f, stroke);
        break;
    case UiGlyph::Close:
        target.DrawLine(pt(0.24f, 0.24f), pt(0.76f, 0.76f), brush, sw, stroke);
        target.DrawLine(pt(0.76f, 0.24f), pt(0.24f, 0.76f), brush, sw, stroke);
        break;
    case UiGlyph::Folder: {
        const auto f = D2D1::RectF(pt(0.14f, 0.30f).x, pt(0.14f, 0.30f).y, pt(0.86f, 0.80f).x, pt(0.86f, 0.80f).y);
        target.DrawRoundedRectangle(D2D1::RoundedRect(f, u * 0.10f, u * 0.10f), brush, sw, stroke);
        target.DrawLine(pt(0.16f, 0.30f), pt(0.22f, 0.20f), brush, sw, stroke);
        target.DrawLine(pt(0.22f, 0.20f), pt(0.44f, 0.20f), brush, sw, stroke);
        target.DrawLine(pt(0.44f, 0.20f), pt(0.50f, 0.30f), brush, sw, stroke);
        break;
    }
    case UiGlyph::Edit:
        target.DrawLine(pt(0.22f, 0.78f), pt(0.32f, 0.56f), brush, sw, stroke);
        target.DrawLine(pt(0.32f, 0.56f), pt(0.68f, 0.20f), brush, sw, stroke);
        target.DrawLine(pt(0.68f, 0.20f), pt(0.80f, 0.32f), brush, sw, stroke);
        target.DrawLine(pt(0.80f, 0.32f), pt(0.44f, 0.68f), brush, sw, stroke);
        target.DrawLine(pt(0.44f, 0.68f), pt(0.22f, 0.78f), brush, sw, stroke);
        break;
    case UiGlyph::None:
        break;
    }
}

void draw_theme_divider(HDC dc, RECT line, const UiTheme& theme, D2D1_COLOR_F background) {
    // A GDI brush ignores alpha. Composite the hairline first, especially on dark cards.
    const auto surface = composite_over(background, theme.canvas_bg);
    const auto previous = SetDCBrushColor(dc, to_colorref(composite_over(theme.divider, surface)));
    FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}

bool draw_tool_glyph_cd(const NMCUSTOMDRAW& draw, const UiTheme& theme, int dpi, D2D1_COLOR_F background,
                        UiGlyph glyph, bool active, UiControlPainter& painter) {
    // The native button retains its full caption for keyboard access, tooltips and screen readers.
    const auto control = draw.hdr.hwndFrom;
    RECT area{};
    if (glyph == UiGlyph::None || !GetClientRect(control, &area)) return false;
    auto* target = painter.begin(draw.hdc, area);
    if (!target) return false;
    const bool disabled = (draw.uItemState & CDIS_DISABLED) || !IsWindowEnabled(control);
    const bool hot = !disabled && (draw.uItemState & (CDIS_HOT | CDIS_SELECTED));
    const bool focus = (draw.uItemState & CDIS_FOCUS) || focus_visible(control);
    const float scale = dpi / 96.0f;
    const float cx = area.right * 0.5f, cy = area.bottom * 0.5f;
    const auto radius = std::max(1.0f, std::min({9.5f * scale, cx - 3 * scale, cy - 3 * scale}));
    const auto frame = D2D1::RoundedRect(D2D1::RectF(scale, scale, 2 * cx - scale, 2 * cy - scale), 7 * scale, 7 * scale);
    auto* brush = painter.brush(theme.ink_secondary);
    target->Clear(composite_over(background, theme.canvas_bg));
    if (!disabled && (active || hot)) {
        brush->SetColor(active || theme.contrast ? theme.active_soft_fill : theme.hover_fill);
        target->FillRoundedRectangle(frame, brush);
    }
    const auto ink = disabled ? (theme.contrast ? sys_d2d_color(COLOR_GRAYTEXT) : theme.ink_muted)
                   : theme.contrast && (hot || active) ? theme.on_accent
                   : active ? theme.accent : hot ? theme.ink_primary : theme.ink_secondary;
    draw_ui_glyph(*target, brush, painter.round_stroke(), glyph,
                  D2D1::RectF(cx - radius, cy - radius, cx + radius, cy + radius), ink, 1.55f * scale);
    if (focus || theme.contrast) {
        brush->SetColor(theme.contrast ? theme.ink_primary : theme.accent);
        target->DrawRoundedRectangle(frame, brush, (focus ? 1.6f : 1.0f) * scale);
    }
    painter.end();
    if (theme.contrast && focus) {
        InflateRect(&area, -MulDiv(3, dpi, 96), -MulDiv(3, dpi, 96));
        DrawFocusRect(draw.hdc, &area);
    }
    return true;
}

bool draw_themed_button_cd(const NMCUSTOMDRAW& draw, HFONT font, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, bool primary, bool active,
                           UiGlyph glyph, UiControlPainter* painter, bool segmented_item, const wchar_t* display_title) {
    if (theme.contrast) return false;
    const HWND control = draw.hdr.hwndFrom;
    if (!class_is(control, WC_BUTTONW)) return false;
    const auto style = GetWindowLongPtrW(control, GWL_STYLE);
    const auto type = style & BS_TYPEMASK;
    const bool pushlike = (style & BS_PUSHLIKE) != 0;
    const bool checkbox = (type == BS_AUTOCHECKBOX || type == BS_CHECKBOX) && !pushlike;
    const bool push = type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON ||
                      ((type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTORADIOBUTTON ||
                        type == BS_RADIOBUTTON) && pushlike);
    if (!checkbox && !push) return false;

    const auto u = [dpi](int v) { return MulDiv(v, dpi, 96); };
    const float scale = dpi / 96.0f;
    const bool disabled = (draw.uItemState & CDIS_DISABLED) != 0 || !IsWindowEnabled(control);
    const bool hot = !disabled && (draw.uItemState & CDIS_HOT) != 0;
    const bool pressed = !disabled && (draw.uItemState & CDIS_SELECTED) != 0;
    const bool checked = (type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTORADIOBUTTON) &&
                         SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool focused = focus_visible(control);
    const bool is_active = !disabled && (active || (pushlike && checked));
    const bool is_primary = !disabled && primary;

    // A compact title affects only the visible label. Keep the control's
    // complete name for keyboard navigation, tooltips and assistive clients.
    wchar_t caption[256]{};
    if (!display_title) GetWindowTextW(control, caption, static_cast<int>(std::size(caption)));
    const auto label = display_title ? display_title : caption;
    RECT r{};
    GetClientRect(control, &r);
    if (r.right <= r.left || r.bottom <= r.top) return true;

    const D2D1_COLOR_F opaque_surface = composite_over(surface_bg, theme.canvas_bg);
    const auto ink = disabled ? theme.ink_muted : theme.ink_primary;
    const auto txt_color = checkbox ? ink
                         : is_primary ? theme.on_accent
                         : is_active ? theme.accent
                         : (segmented_item && !hot ? theme.ink_secondary : ink);

    const int saved = SaveDC(draw.hdc);
    if (font) SelectObject(draw.hdc, font);
    SetBkMode(draw.hdc, TRANSPARENT);
    const bool hide_accel = (SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL) != 0;
    const UINT prefix_flag = hide_accel ? DT_HIDEPREFIX : 0u;
    std::wstring visible_label;
    for (int i = 0; label[i]; ++i) {
        if (label[i] == L'&') {
            if (label[i + 1] == L'&') { visible_label.push_back(L'&'); ++i; }
            continue;
        }
        visible_label.push_back(label[i]);
    }
    SIZE text_extent{};
    const int label_len = static_cast<int>(visible_label.size());
    if (label_len > 0) GetTextExtentPoint32W(draw.hdc, visible_label.c_str(), label_len, &text_extent);

    // Measure checkbox pill switch width dynamically so long English labels never clip.
    int switch_w = u(28), switch_h = u(16), switch_gap = u(6);
    if (checkbox) {
        const int spare = (r.right - r.left) - text_extent.cx;
        if (spare < u(34)) {
            switch_gap = u(4);
            switch_w = std::clamp(spare - switch_gap - u(2), u(18), u(26));
            switch_h = std::clamp(switch_w * 58 / 100, u(11), u(15));
        }
    }

    // Decide whether a push button renders as a pure vector icon or has room for a vector glyph beside its text.
    const int glyph_sz = u(13);
    const int glyph_gap = u(4);
    const bool icon_only = !checkbox && glyph != UiGlyph::None &&
        (label_len == 0 ||
         (glyph == UiGlyph::ArrowUp && visible_label == L"↑") ||
         (glyph == UiGlyph::ArrowDown && visible_label == L"↓"));
    const bool draw_glyph = !checkbox && glyph != UiGlyph::None &&
        (icon_only || (r.right - r.left) >= text_extent.cx + glyph_sz + glyph_gap + u(10));

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    bool painted_d2d = false;

    if (auto* target = d2d.begin(draw.hdc, r)) {
        painted_d2d = true;
        target->Clear(opaque_surface);
        auto* br = d2d.brush(opaque_surface);

        if (checkbox) {
            const float top = ((r.bottom - r.top) - static_cast<float>(switch_h)) * 0.5f;
            const D2D1_RECT_F track = D2D1::RectF(0.5f, top + 0.5f, static_cast<float>(switch_w) - 0.5f,
                                                  top + static_cast<float>(switch_h) - 0.5f);
            const float radius = (track.bottom - track.top) * 0.5f;
            const auto rounded = D2D1::RoundedRect(track, radius, radius);
            const D2D1_COLOR_F track_fill = checked
                ? (disabled ? theme.ink_muted : (pressed ? theme.accent_bottom : (hot ? blend(theme.accent, color(0xffffffff), 0.10f) : theme.accent)))
                : (disabled ? theme.divider : (pressed || hot ? blend(theme.switch_off_bg, theme.ink_secondary, 0.18f) : theme.switch_off_bg));
            br->SetColor(track_fill);
            target->FillRoundedRectangle(rounded, br);
            const D2D1_COLOR_F track_border = (focused || (hot && !disabled)) ? theme.accent
                                            : checked ? with_alpha(theme.accent, 0.9f) : theme.border_strong;
            br->SetColor(track_border);
            target->DrawRoundedRectangle(rounded, br, std::max(1.0f, (focused ? 1.5f : 0.9f) * scale));

            const float pad = std::max(1.8f, 2.2f * scale);
            const float knob_r = std::max(2.5f, (track.bottom - track.top) * 0.5f - pad);
            const float cx = checked ? (track.right - pad - knob_r) : (track.left + pad + knob_r);
            const float cy = (track.top + track.bottom) * 0.5f;
            br->SetColor(color(0x36000000));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 0.7f * scale), knob_r, knob_r), br);
            br->SetColor(disabled ? with_alpha(color(0xffffffff), 0.72f) : color(0xffffffff));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), knob_r, knob_r), br);
        } else {
            const float inset = segmented_item ? std::max(1.0f, 1.5f * scale) : 0.5f;
            const D2D1_RECT_F box_f = D2D1::RectF(inset, inset,
                                                  static_cast<float>(r.right - r.left) - inset,
                                                  static_cast<float>(r.bottom - r.top) - inset);
            const float radius = std::min((segmented_item ? 6.0f : 6.5f) * scale,
                                          std::min(box_f.right - box_f.left, box_f.bottom - box_f.top) * 0.48f);
            const auto rounded = D2D1::RoundedRect(box_f, radius, radius);

            if (is_primary) {
                D2D1_COLOR_F top_c = theme.accent_top;
                D2D1_COLOR_F bot_c = theme.accent_bottom;
                if (pressed) {
                    top_c = blend(theme.accent_bottom, color(0xff000000), 0.10f);
                    bot_c = blend(theme.accent_top, color(0xff000000), 0.08f);
                } else if (hot) {
                    top_c = blend(theme.accent_top, color(0xffffffff), 0.08f);
                    bot_c = blend(theme.accent_bottom, color(0xffffffff), 0.05f);
                }
                if (const auto grad = vertical_gradient(*target, box_f, top_c, bot_c))
                    target->FillRoundedRectangle(rounded, grad.Get());
                else {
                    br->SetColor(top_c);
                    target->FillRoundedRectangle(rounded, br);
                }
                draw_top_specular(*target, br, box_f, radius,
                                  with_alpha(color(0xffffffff), pressed ? 0.10f : (hot ? 0.30f : 0.22f)), scale);
                br->SetColor(focused ? color(0xffffffff) : with_alpha(color(0xff000000), theme.dark ? 0.34f : 0.14f));
                target->DrawRoundedRectangle(rounded, br, std::max(0.85f, (focused ? 1.5f : 0.85f) * scale));
            } else if (segmented_item) {
                if (is_active) {
                    if (!theme.dark) {
                        const D2D1_RECT_F sh = D2D1::RectF(box_f.left, box_f.top + 1.0f * scale,
                                                           box_f.right, box_f.bottom + 1.0f * scale);
                        br->SetColor(color(0x160f1a2e));
                        target->FillRoundedRectangle(D2D1::RoundedRect(sh, radius, radius), br);
                    }
                    br->SetColor(theme.seg_active_bg);
                    target->FillRoundedRectangle(rounded, br);
                    draw_top_specular(*target, br, box_f, radius, theme.porcelain_specular, scale);
                    br->SetColor(focused ? theme.accent : theme.border_strong);
                    target->DrawRoundedRectangle(rounded, br, std::max(1.0f, 1.0f * scale));
                } else if (hot || pressed) {
                    br->SetColor(pressed ? theme.active_soft_fill : theme.hover_fill);
                    target->FillRoundedRectangle(rounded, br);
                }
                if (focused && !is_active) draw_focus_outline(*target, br, box_f, radius, theme, scale);
            } else {
                if (is_active) {
                    br->SetColor(theme.active_soft_fill);
                    target->FillRoundedRectangle(rounded, br);
                    br->SetColor(theme.accent);
                    target->DrawRoundedRectangle(rounded, br, std::max(1.0f, 1.15f * scale));
                } else if (disabled) {
                    br->SetColor(with_alpha(theme.control_bg, 0.55f));
                    target->FillRoundedRectangle(rounded, br);
                    br->SetColor(theme.border_hairline);
                    target->DrawRoundedRectangle(rounded, br, std::max(0.85f, 0.85f * scale));
                } else {
                    if (!theme.dark && !pressed) {
                        const D2D1_RECT_F sh = D2D1::RectF(box_f.left, box_f.top + 0.9f * scale,
                                                           box_f.right, box_f.bottom + 0.9f * scale);
                        br->SetColor(color(0x0f0f1a2e));
                        target->FillRoundedRectangle(D2D1::RoundedRect(sh, radius, radius), br);
                    }
                    const D2D1_COLOR_F top_c = pressed ? theme.active_soft_fill
                                             : hot ? theme.control_hover
                                             : (theme.dark ? theme.control_bg : theme.porcelain_top);
                    const D2D1_COLOR_F bot_c = pressed ? theme.active_soft_fill
                                             : hot ? theme.control_hover
                                             : (theme.dark ? blend(theme.control_bg, color(0xff000000), 0.08f) : theme.porcelain_bottom);
                    if (const auto grad = vertical_gradient(*target, box_f, top_c, bot_c))
                        target->FillRoundedRectangle(rounded, grad.Get());
                    else {
                        br->SetColor(top_c);
                        target->FillRoundedRectangle(rounded, br);
                    }
                    if (!pressed) draw_top_specular(*target, br, box_f, radius, theme.porcelain_specular, scale);
                    br->SetColor((focused || hot) ? theme.accent : theme.border_strong);
                    target->DrawRoundedRectangle(rounded, br, std::max(1.0f, 1.0f * scale));
                }
                if (focused && !is_primary) draw_focus_outline(*target, br, box_f, radius, theme, scale);
            }

            if (draw_glyph) {
                const float total_w = static_cast<float>(glyph_sz + ((!icon_only && label_len > 0) ? glyph_gap + text_extent.cx : 0));
                const float gx = ((r.right - r.left) - total_w) * 0.5f;
                const float gy = ((r.bottom - r.top) - static_cast<float>(glyph_sz)) * 0.5f;
                draw_ui_glyph(*target, br, d2d.round_stroke(), glyph,
                              D2D1::RectF(gx, gy, gx + static_cast<float>(glyph_sz), gy + static_cast<float>(glyph_sz)),
                              txt_color, std::max(1.3f, 1.35f * scale));
            }
        }
        d2d.end();
    }

    if (!painted_d2d) {
        // Fallback to clean GDI painting if Direct2D DC binding isn't available.
        SelectObject(draw.hdc, GetStockObject(DC_BRUSH));
        SelectObject(draw.hdc, GetStockObject(DC_PEN));
        SetDCBrushColor(draw.hdc, to_colorref(opaque_surface));
        FillRect(draw.hdc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (checkbox) {
            const LONG top = (r.bottom - switch_h) / 2;
            const RECT tr{0, top, switch_w, top + switch_h};
            SetDCBrushColor(draw.hdc, to_colorref(checked ? theme.accent : theme.switch_off_bg));
            SetDCPenColor(draw.hdc, to_colorref(checked || focused ? theme.accent : composite_over(theme.border_strong, opaque_surface)));
            RoundRect(draw.hdc, tr.left, tr.top, tr.right, tr.bottom, switch_h, switch_h);
            const int d = std::max(4, switch_h - u(4));
            const int kx = checked ? (tr.right - u(2) - d) : (tr.left + u(2));
            const int ky = top + (switch_h - d) / 2;
            SetDCBrushColor(draw.hdc, RGB(255, 255, 255));
            SetDCPenColor(draw.hdc, RGB(255, 255, 255));
            Ellipse(draw.hdc, kx, ky, kx + d, ky + d);
        } else {
            const auto fill = is_primary ? (pressed ? theme.accent_bottom : theme.accent_top)
                            : is_active ? composite_over(theme.active_soft_fill, opaque_surface)
                            : disabled ? opaque_surface
                            : hot ? theme.control_hover : theme.control_bg;
            SetDCBrushColor(draw.hdc, to_colorref(fill));
            SetDCPenColor(draw.hdc, to_colorref((focused || hot || is_active) ? theme.accent : composite_over(theme.border_strong, opaque_surface)));
            RoundRect(draw.hdc, r.left, r.top, r.right, r.bottom, u(12), u(12));
        }
    }

    // Crisp ClearType label text via GDI so font metrics match layout & tests identically.
    SetTextColor(draw.hdc, to_colorref(txt_color));
    if (checkbox) {
        RECT txt = r;
        txt.left = switch_w + switch_gap;
        DrawTextW(draw.hdc, label, -1, &txt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | prefix_flag | DT_END_ELLIPSIS);
        if (focused) {
            RECT focus_r = txt;
            focus_r.left = std::max(r.left, focus_r.left - u(2));
            focus_r.right = std::min(r.right, focus_r.left + text_extent.cx + u(4));
            InflateRect(&focus_r, 0, -u(2));
            DrawFocusRect(draw.hdc, &focus_r);
        }
    } else if (label_len > 0 && !(painted_d2d && icon_only)) {
        RECT txt = r;
        if (draw_glyph) {
            const int total_w = glyph_sz + glyph_gap + text_extent.cx;
            txt.left = ((r.right - r.left) - total_w) / 2 + glyph_sz + glyph_gap;
            DrawTextW(draw.hdc, label, -1, &txt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | prefix_flag | DT_END_ELLIPSIS);
        } else {
            DrawTextW(draw.hdc, label, -1, &txt, DT_CENTER | DT_SINGLELINE | DT_VCENTER | prefix_flag | DT_END_ELLIPSIS);
        }
    }

    RestoreDC(draw.hdc, saved);
    return true;
}

LRESULT draw_themed_trackbar_cd(const NMCUSTOMDRAW& draw, const UiTheme& theme, int dpi,
                                D2D1_COLOR_F surface_bg, UiControlPainter* painter) {
    if (theme.contrast) return CDRF_DODEFAULT;
    const HWND control = draw.hdr.hwndFrom;
    if (!class_is(control, TRACKBAR_CLASSW)) return CDRF_DODEFAULT;

    if (draw.dwDrawStage == CDDS_PREPAINT) {
        // Paint entire sleek MSnip-style fine slider in one crisp antialiased pass.
        RECT client{}, channel{}, thumb{};
        GetClientRect(control, &client);
        SendMessageW(control, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
        SendMessageW(control, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
        if (client.right <= client.left || client.bottom <= client.top) return CDRF_SKIPDEFAULT;

        const float scale = dpi / 96.0f;
        const bool disabled = !IsWindowEnabled(control);
        const bool focused = focus_visible(control);
        const D2D1_COLOR_F opaque_bg = composite_over(surface_bg, theme.canvas_bg);

        const float track_h = std::max(3.5f, 4.0f * scale);
        const float mid_y = (client.top + client.bottom) * 0.5f;
        const float pad_x = std::max(7.0f, 8.0f * scale);
        const float track_left = channel.right > channel.left ? static_cast<float>(channel.left) : pad_x;
        const float track_right = std::max(track_left, channel.right > channel.left ? static_cast<float>(channel.right) : (client.right - pad_x));
        const float thumb_cx = thumb.right > thumb.left
            ? std::clamp((thumb.left + thumb.right) * 0.5f, track_left, track_right)
            : track_left;

        UiControlPainter local_painter;
        UiControlPainter& d2d = painter ? *painter : local_painter;
        if (auto* target = d2d.begin(draw.hdc, client)) {
            target->Clear(opaque_bg);
            auto* br = d2d.brush(opaque_bg);

            const D2D1_RECT_F tr = D2D1::RectF(track_left, mid_y - track_h * 0.5f, track_right, mid_y + track_h * 0.5f);
            const float tr_r = track_h * 0.5f;
            br->SetColor(theme.dark ? color(0x28ffffff) : color(0x1f0f1a2e));
            target->FillRoundedRectangle(D2D1::RoundedRect(tr, tr_r, tr_r), br);

            if (thumb_cx > track_left + 1.0f) {
                const D2D1_RECT_F filled = D2D1::RectF(track_left, tr.top, thumb_cx, tr.bottom);
                br->SetColor(disabled ? theme.ink_muted : theme.accent);
                target->FillRoundedRectangle(D2D1::RoundedRect(filled, tr_r, tr_r), br);
            }

            const float knob_r = std::max(5.0f, (focused ? 6.5f : 5.75f) * scale);
            br->SetColor(color(0x42000000));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_cx, mid_y + 1.0f * scale), knob_r, knob_r), br);
            br->SetColor(disabled ? theme.control_bg : color(0xffffffff));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_cx, mid_y), knob_r, knob_r), br);
            br->SetColor(focused ? theme.accent : (theme.dark ? color(0x30ffffff) : color(0x33000000)));
            target->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_cx, mid_y), knob_r, knob_r),
                                br, std::max(0.85f, (focused ? 1.6f : 0.85f) * scale));
            d2d.end();
        }
        return CDRF_SKIPDEFAULT;
    }
    return CDRF_DODEFAULT;
}

void draw_themed_combo(HWND control, HDC dc, HFONT font, const UiTheme& theme, int dpi,
                       D2D1_COLOR_F surface_bg, UiControlPainter* painter, UiGlyph leading) {
    RECT r{};
    GetClientRect(control, &r);
    if (r.right <= r.left || r.bottom <= r.top) return;

    const auto u = [dpi](int v) { return MulDiv(v, dpi, 96); };
    const float scale = dpi / 96.0f;
    const bool enabled = IsWindowEnabled(control) != FALSE;
    const bool menu = class_is(control, WC_BUTTONW);
    const bool open = menu ? (SendMessageW(control, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0
                           : SendMessageW(control, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const bool editable = !menu && (GetWindowLongPtrW(control, GWL_STYLE) & CBS_DROPDOWNLIST) == CBS_DROPDOWN;
    const bool focused = GetFocus() == control || (editable && IsChild(control, GetFocus()));
    const D2D1_COLOR_F opaque_bg = composite_over(surface_bg, theme.canvas_bg);

    const int saved = SaveDC(dc);
    if (editable) {
        COMBOBOXINFO info{};
        info.cbSize = sizeof(info);
        if (GetComboBoxInfo(control, &info) && info.hwndItem && IsWindowVisible(info.hwndItem)) {
            RECT edit_r{};
            GetWindowRect(info.hwndItem, &edit_r);
            MapWindowPoints(nullptr, control, reinterpret_cast<POINT*>(&edit_r), 2);
            ExcludeClipRect(dc, edit_r.left, edit_r.top, edit_r.right, edit_r.bottom);
        }
    }

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    bool painted_d2d = false;
    if (auto* target = d2d.begin(dc, r)) {
        painted_d2d = true;
        target->Clear(opaque_bg);
        auto* br = d2d.brush(opaque_bg);
        const D2D1_RECT_F box_f = D2D1::RectF(0.5f, 0.5f, static_cast<float>(r.right) - 0.5f, static_cast<float>(r.bottom) - 0.5f);
        const float radius = std::min(6.5f * scale, (box_f.bottom - box_f.top) * 0.45f);
        const auto rounded = D2D1::RoundedRect(box_f, radius, radius);

        const D2D1_COLOR_F fill = open ? composite_over(theme.active_soft_fill, theme.input_bg)
                                : enabled ? theme.input_bg : with_alpha(theme.card_bg, 0.7f);
        br->SetColor(fill);
        target->FillRoundedRectangle(rounded, br);
        br->SetColor(focused || open ? theme.accent : theme.border_strong);
        target->DrawRoundedRectangle(rounded, br, std::max(1.0f, (focused ? 1.35f : 1.0f) * scale));

        // Crisp antialiased chevron arrow.
        const float cx = static_cast<float>(r.right) - 12.0f * scale;
        const float cy = static_cast<float>(r.bottom) * 0.5f;
        const float dx = 3.6f * scale, dy = 2.1f * scale;
        br->SetColor(enabled ? theme.ink_secondary : theme.ink_muted);
        target->DrawLine(D2D1::Point2F(cx - dx, cy - dy * 0.5f), D2D1::Point2F(cx, cy + dy),
                         br, std::max(1.25f, 1.3f * scale), d2d.round_stroke());
        target->DrawLine(D2D1::Point2F(cx, cy + dy), D2D1::Point2F(cx + dx, cy - dy * 0.5f),
                         br, std::max(1.25f, 1.3f * scale), d2d.round_stroke());
        if (!editable && leading != UiGlyph::None) {
            draw_ui_glyph(*target, br, d2d.round_stroke(), leading,
                          D2D1::RectF(static_cast<float>(u(10)), cy - u(7), static_cast<float>(u(24)), cy + u(7)),
                          enabled ? theme.ink_secondary : theme.ink_muted, std::max(1.0f, scale));
        }
        d2d.end();
    }

    if (!painted_d2d) {
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, to_colorref(opaque_bg));
        FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, to_colorref(enabled ? theme.input_bg : opaque_bg));
        SetDCPenColor(dc, to_colorref(focused ? theme.accent : composite_over(theme.border_strong, opaque_bg)));
        RoundRect(dc, r.left, r.top, r.right, r.bottom, u(12), u(12));
    }

    if (!editable) {
        if (font) SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, to_colorref(enabled ? theme.ink_primary : theme.ink_muted));
        wchar_t label[512]{};
        GetWindowTextW(control, label, static_cast<int>(std::size(label)));
        RECT txt = r;
        txt.left += u(painted_d2d && leading != UiGlyph::None ? 30 : 9);
        txt.right -= u(24);
        DrawTextW(dc, label, -1, &txt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
    RestoreDC(dc, saved);
}

void draw_themed_edit_frame(HWND control, const UiTheme& theme, int dpi,
                            D2D1_COLOR_F surface_bg, UiControlPainter* painter) {
    if (theme.contrast) return;
    const auto dc = GetWindowDC(control);
    if (!dc) return;

    RECT frame{}, client{};
    GetWindowRect(control, &frame);
    GetClientRect(control, &client);
    MapWindowPoints(control, nullptr, reinterpret_cast<POINT*>(&client), 2);
    OffsetRect(&client, -frame.left, -frame.top);
    OffsetRect(&frame, -frame.left, -frame.top);

    const float scale = dpi / 96.0f;
    const bool focused = GetFocus() == control;
    const bool enabled = IsWindowEnabled(control) != FALSE;
    const bool has_scroll = (GetWindowLongPtrW(control, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL)) != 0;
    const bool thin_border = client.left <= 1 && client.top <= 1;
    const D2D1_COLOR_F opaque_bg = composite_over(surface_bg, theme.canvas_bg);

    const int saved = SaveDC(dc);
    if (has_scroll) {
        // Keep native scrollbars intact; only paint the outer border perimeter.
        const int bw = std::max(1, static_cast<int>(std::min<LONG>({client.left, client.top, static_cast<LONG>(MulDiv(2, dpi, 96))})));
        ExcludeClipRect(dc, frame.left + bw, frame.top + bw, frame.right - bw, frame.bottom - bw);
    } else {
        ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    }

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    bool painted_d2d = false;
    if (auto* target = d2d.begin(dc, frame)) {
        painted_d2d = true;
        target->Clear(opaque_bg);
        auto* br = d2d.brush(opaque_bg);
        const D2D1_RECT_F box_f = D2D1::RectF(0.5f, 0.5f, static_cast<float>(frame.right) - 0.5f, static_cast<float>(frame.bottom) - 0.5f);
        const float radius = (has_scroll || thin_border) ? 1.5f * scale : std::min(6.0f * scale, (box_f.bottom - box_f.top) * 0.35f);
        const auto rounded = D2D1::RoundedRect(box_f, radius, radius);
        br->SetColor(enabled ? theme.input_bg : opaque_bg);
        target->FillRoundedRectangle(rounded, br);
        br->SetColor(focused ? theme.accent : theme.border_strong);
        target->DrawRoundedRectangle(rounded, br, std::max(1.0f, (focused ? 1.5f : 1.0f) * scale));
        d2d.end();
    }

    if (!painted_d2d) {
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, to_colorref(opaque_bg));
        FillRect(dc, &frame, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetDCBrushColor(dc, to_colorref(theme.input_bg));
        SetDCPenColor(dc, to_colorref(focused ? theme.accent : composite_over(theme.border_strong, opaque_bg)));
        if (has_scroll || thin_border) Rectangle(dc, frame.left, frame.top, frame.right, frame.bottom);
        else RoundRect(dc, frame.left, frame.top, frame.right, frame.bottom, MulDiv(10, dpi, 96), MulDiv(10, dpi, 96));
    }

    RestoreDC(dc, saved);
    ReleaseDC(control, dc);
}

void draw_themed_updown(HWND control, HDC dc, const UiTheme& theme, int dpi,
                        D2D1_COLOR_F surface_bg, UiControlPainter* painter) {
    RECT r{};
    GetClientRect(control, &r);
    if (r.right <= r.left || r.bottom <= r.top) return;

    const float scale = dpi / 96.0f;
    const bool enabled = IsWindowEnabled(control) != FALSE;
    const D2D1_COLOR_F opaque_bg = composite_over(surface_bg, theme.canvas_bg);
    POINT pt{};
    GetCursorPos(&pt);
    ScreenToClient(control, &pt);
    const bool inside = enabled && PtInRect(&r, pt) != FALSE;
    const float mid_y = static_cast<float>(r.bottom) * 0.5f;
    const bool hot_top = inside && static_cast<float>(pt.y) < mid_y;
    const bool hot_bot = inside && static_cast<float>(pt.y) >= mid_y;

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    if (auto* target = d2d.begin(dc, r)) {
        target->Clear(opaque_bg);
        auto* br = d2d.brush(opaque_bg);
        const D2D1_RECT_F box_f = D2D1::RectF(1.0f, 0.5f, static_cast<float>(r.right) - 0.5f, static_cast<float>(r.bottom) - 0.5f);
        const float radius = std::min(5.0f * scale, (box_f.right - box_f.left) * 0.45f);
        const auto rounded = D2D1::RoundedRect(box_f, radius, radius);
        br->SetColor(theme.control_bg);
        target->FillRoundedRectangle(rounded, br);

        if (hot_top) {
            br->SetColor(theme.control_hover);
            target->FillRectangle(D2D1::RectF(box_f.left + 1.0f, box_f.top + 1.0f, box_f.right - 1.0f, mid_y), br);
        } else if (hot_bot) {
            br->SetColor(theme.control_hover);
            target->FillRectangle(D2D1::RectF(box_f.left + 1.0f, mid_y, box_f.right - 1.0f, box_f.bottom - 1.0f), br);
        }

        br->SetColor(theme.divider);
        target->DrawLine(D2D1::Point2F(box_f.left + 1.5f, mid_y), D2D1::Point2F(box_f.right - 1.5f, mid_y), br, 1.0f);
        br->SetColor(inside ? theme.accent : theme.border_strong);
        target->DrawRoundedRectangle(rounded, br, std::max(1.0f, 1.0f * scale));

        const float cx = (box_f.left + box_f.right) * 0.5f;
        const float dx = 3.0f * scale, dy = 1.8f * scale;
        const float top_cy = (box_f.top + mid_y) * 0.5f;
        const float bot_cy = (mid_y + box_f.bottom) * 0.5f;
        const float sw = std::max(1.2f, 1.25f * scale);
        br->SetColor(enabled ? (hot_top ? theme.accent : theme.ink_secondary) : theme.ink_muted);
        target->DrawLine(D2D1::Point2F(cx - dx, top_cy + dy * 0.5f), D2D1::Point2F(cx, top_cy - dy * 0.7f), br, sw, d2d.round_stroke());
        target->DrawLine(D2D1::Point2F(cx, top_cy - dy * 0.7f), D2D1::Point2F(cx + dx, top_cy + dy * 0.5f), br, sw, d2d.round_stroke());
        br->SetColor(enabled ? (hot_bot ? theme.accent : theme.ink_secondary) : theme.ink_muted);
        target->DrawLine(D2D1::Point2F(cx - dx, bot_cy - dy * 0.5f), D2D1::Point2F(cx, bot_cy + dy * 0.7f), br, sw, d2d.round_stroke());
        target->DrawLine(D2D1::Point2F(cx, bot_cy + dy * 0.7f), D2D1::Point2F(cx + dx, bot_cy - dy * 0.5f), br, sw, d2d.round_stroke());
        d2d.end();
    }
}

void draw_themed_tab_strip(HWND control, HDC dc, const TabStripState& state, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, std::span<const UiGlyph> glyphs,
                           UiControlPainter& d2d) {
    RECT area{};
    GetClientRect(control, &area);
    if (area.right <= area.left || area.bottom <= area.top) return;

    const auto u = [dpi](int v) { return MulDiv(v, dpi, 96); };
    const float scale = dpi / 96.0f;
    const D2D1_COLOR_F opaque_bg = composite_over(surface_bg, theme.canvas_bg);
    const int selected = TabCtrl_GetCurSel(control);
    const int count = TabCtrl_GetItemCount(control);
    const bool focused = focus_visible(control);

    struct TabSlot {
        RECT rect{};
        std::wstring label;
        UiGlyph glyph{UiGlyph::None};
        bool active{};
        bool hovered{};
        HFONT font{};
        int text_cx{};
        bool show_glyph{};
    };
    std::vector<TabSlot> slots;
    slots.reserve(static_cast<size_t>(std::max(0, count)));

    const int saved = SaveDC(dc);
    SetBkMode(dc, TRANSPARENT);

    const int track_top = (static_cast<int>(area.bottom) - u(28)) / 2;
    const RECT track{0, track_top, area.right, track_top + u(28)};
    const int glyph_sz = u(13), glyph_gap = u(5);

    for (int i = 0; i < count; ++i) {
        RECT r{};
        wchar_t label[80]{};
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = label;
        item.cchTextMax = static_cast<int>(std::size(label));
        if (!TabCtrl_GetItemRect(control, i, &r) || !TabCtrl_GetItem(control, i, &item)) continue;
        r.top = (area.bottom - u(24)) / 2;
        r.bottom = r.top + u(24);
        TabSlot slot;
        slot.rect = r;
        slot.label = label;
        slot.active = (i == selected);
        slot.hovered = state.pressed < 0 && state.hover == i;
        slot.font = slot.active && state.selected ? state.selected : state.normal;
        if (slot.font) SelectObject(dc, slot.font);
        if (static_cast<size_t>(i) < glyphs.size()) slot.glyph = glyphs[static_cast<size_t>(i)];
        SIZE sz{};
        GetTextExtentPoint32W(dc, slot.label.c_str(), static_cast<int>(slot.label.size()), &sz);
        slot.text_cx = sz.cx;
        slot.show_glyph = slot.glyph != UiGlyph::None && (r.right - r.left) >= sz.cx + glyph_sz + glyph_gap + u(10);
        slots.push_back(std::move(slot));
    }

    if (auto* target = d2d.begin(dc, area)) {
        target->Clear(opaque_bg);
        auto* br = d2d.brush(opaque_bg);

        const D2D1_RECT_F track_f = D2D1::RectF(0.5f, static_cast<float>(track.top) + 0.5f,
                                                static_cast<float>(track.right) - 0.5f, static_cast<float>(track.bottom) - 0.5f);
        const float track_r = 9.0f * scale;
        br->SetColor(theme.seg_track_bg);
        target->FillRoundedRectangle(D2D1::RoundedRect(track_f, track_r, track_r), br);
        br->SetColor(theme.border_hairline);
        target->DrawRoundedRectangle(D2D1::RoundedRect(track_f, track_r, track_r), br, std::max(1.0f, 1.0f * scale));

        const bool pressed = state.pressed == selected && state.hover == selected;
        const auto accent = theme.dark ? blend(theme.accent, theme.ink_primary, 0.28f) : theme.accent;
        for (size_t i = 1; i < slots.size(); ++i) {
            const auto& prev = slots[i - 1];
            const auto& next = slots[i];
            if (prev.active || next.active) continue;
            const float x = std::floor((prev.rect.right + next.rect.left) * 0.5f) + 0.5f;
            br->SetColor(theme.border_strong);
            target->DrawLine({x, track.top + 7 * scale}, {x, track.bottom - 7 * scale}, br, std::max(1.0f, scale));
        }
        for (const auto& slot : slots) {
            if (slot.active) {
                const D2D1_RECT_F pill = D2D1::RectF(
                    static_cast<float>(slot.rect.left) + 3.0f * scale, static_cast<float>(slot.rect.top),
                    static_cast<float>(slot.rect.right) - 3.0f * scale, static_cast<float>(slot.rect.bottom));
                const float pill_r = 6.5f * scale;
                if (!theme.dark) {
                    const D2D1_RECT_F sh = D2D1::RectF(pill.left, pill.top + 1.0f * scale, pill.right, pill.bottom + 1.0f * scale);
                    br->SetColor(color(0x160f1a2e));
                    target->FillRoundedRectangle(D2D1::RoundedRect(sh, pill_r, pill_r), br);
                }
                br->SetColor(pressed ? blend(theme.seg_active_bg, color(0xff000000), 0.10f) : theme.seg_active_bg);
                target->FillRoundedRectangle(D2D1::RoundedRect(pill, pill_r, pill_r), br);
                draw_top_specular(*target, br, pill, pill_r, theme.porcelain_specular, scale);
                br->SetColor(focused ? accent : theme.border_hairline);
                target->DrawRoundedRectangle(D2D1::RoundedRect(pill, pill_r, pill_r), br, std::max(1.0f, 1.0f * scale));
            }
            if (slot.show_glyph) {
                const float total_w = static_cast<float>(glyph_sz + glyph_gap + slot.text_cx);
                const float gx = static_cast<float>(slot.rect.left) + ((slot.rect.right - slot.rect.left) - total_w) * 0.5f;
                const float gy = static_cast<float>(slot.rect.top) + ((slot.rect.bottom - slot.rect.top) - static_cast<float>(glyph_sz)) * 0.5f;
                const auto ink = slot.active ? accent : slot.hovered ? theme.ink_primary : theme.ink_secondary;
                draw_ui_glyph(*target, br, d2d.round_stroke(), slot.glyph,
                              D2D1::RectF(gx, gy, gx + static_cast<float>(glyph_sz), gy + static_cast<float>(glyph_sz)),
                              ink, std::max(1.3f, 1.35f * scale));
            }
        }
        d2d.end();
    }

    for (const auto& slot : slots) {
        if (slot.font) SelectObject(dc, slot.font);
        SetTextColor(dc, to_colorref(slot.active || slot.hovered ? theme.ink_primary : theme.ink_secondary));
        RECT txt = slot.rect;
        if (slot.show_glyph) {
            const int total_w = glyph_sz + glyph_gap + slot.text_cx;
            txt.left = slot.rect.left + ((slot.rect.right - slot.rect.left) - total_w) / 2 + glyph_sz + glyph_gap;
            DrawTextW(dc, slot.label.c_str(), -1, &txt, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            DrawTextW(dc, slot.label.c_str(), -1, &txt, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }

    RestoreDC(dc, saved);
}

void draw_themed_card(HDC dc, RECT bounds, float radius_dip, const UiTheme& theme, int dpi,
                      D2D1_COLOR_F outer_bg, UiControlPainter* painter, bool draw_shadow) {
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    const float scale = dpi / 96.0f;
    const float cr = std::min(radius_dip * scale, std::min(bounds.right - bounds.left, bounds.bottom - bounds.top) * 0.45f);
    const D2D1_COLOR_F opaque_outer = composite_over(outer_bg, theme.canvas_bg);

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    if (auto* target = d2d.begin(dc, bounds)) {
        target->Clear(opaque_outer);
        auto* br = d2d.brush(opaque_outer);
        const float w = static_cast<float>(bounds.right - bounds.left);
        const float h = static_cast<float>(bounds.bottom - bounds.top);
        const float sh_pad = (draw_shadow && !theme.contrast && !theme.dark) ? std::max(1.0f, 1.5f * scale) : 0.0f;
        if (sh_pad > 0.0f) {
            const D2D1_RECT_F sh = D2D1::RectF(0.5f, sh_pad, w - 0.5f, h);
            br->SetColor(color(0x0e0f1a2e));
            target->FillRoundedRectangle(D2D1::RoundedRect(sh, cr, cr), br);
        }
        const D2D1_RECT_F r = D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f - sh_pad);
        br->SetColor(theme.card_bg);
        target->FillRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br);
        br->SetColor(theme.contrast ? theme.border_strong : theme.border_hairline);
        target->DrawRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br, std::max(1.0f, 1.0f * scale));
        d2d.end();
    }
}

void draw_themed_segmented_track(HDC dc, RECT bounds, float radius_dip, const UiTheme& theme, int dpi,
                                 D2D1_COLOR_F outer_bg, UiControlPainter* painter) {
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    const float scale = dpi / 96.0f;
    const float cr = std::min(radius_dip * scale, std::min(bounds.right - bounds.left, bounds.bottom - bounds.top) * 0.48f);
    const D2D1_COLOR_F opaque_outer = composite_over(outer_bg, theme.canvas_bg);

    UiControlPainter local_painter;
    UiControlPainter& d2d = painter ? *painter : local_painter;
    if (auto* target = d2d.begin(dc, bounds)) {
        target->Clear(opaque_outer);
        auto* br = d2d.brush(opaque_outer);
        const D2D1_RECT_F r = D2D1::RectF(0.5f, 0.5f,
                                          static_cast<float>(bounds.right - bounds.left) - 0.5f,
                                          static_cast<float>(bounds.bottom - bounds.top) - 0.5f);
        br->SetColor(theme.seg_track_bg);
        target->FillRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br);
        br->SetColor(theme.border_hairline);
        target->DrawRoundedRectangle(D2D1::RoundedRect(r, cr, cr), br, std::max(1.0f, 1.0f * scale));
        d2d.end();
    }
}

namespace {

struct ModernControlState {
    Appearance appearance{Appearance::System};
    SurfaceStyle style{SurfaceStyle::Classic};
    bool on_card{};
    ControlPalette palette{};
    UiControlPainter painter;
};

LRESULT CALLBACK modern_control_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* state = reinterpret_cast<ModernControlState*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, modern_control_proc, id);
        delete state;
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (!state) return DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == modern_theme_sync_msg) {
        state->appearance = static_cast<Appearance>(wp & 0xff);
        state->style = static_cast<SurfaceStyle>((wp >> 8) & 0xff);
        state->on_card = lp != 0;
        apply_dark_scrollbars(hwnd, state->appearance, state->style);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
        return 0;
    }

    // Rich edits also send a large number of caret, measurement and text
    // messages. None of them needs a theme lookup or a system color query.
    switch (msg) {
    case WM_PAINT: case WM_PRINTCLIENT: case WM_ERASEBKGND: case WM_NCPAINT:
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE:
    case CB_SETCURSEL: case CB_RESETCONTENT: case WM_LBUTTONUP:
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_CAPTURECHANGED: case WM_SETTEXT: break;
    default: return DefSubclassProc(hwnd, msg, wp, lp);
    }
    const auto theme = state->palette == ControlPalette::Result ? UiTheme::result(state->appearance, state->style)
                                                               : UiTheme::load(state->appearance, state->style);
    if (theme.contrast) return DefSubclassProc(hwnd, msg, wp, lp);
    const D2D1_COLOR_F surface_bg = state->on_card ? theme.card_bg : theme.canvas_bg;
    const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
    const bool is_combo = class_is(hwnd, WC_COMBOBOXW);

    if (is_combo && msg == WM_ERASEBKGND) return 1;
    if (!is_combo && msg == WM_NCPAINT &&
        ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_CLIENTEDGE) || (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_BORDER))) {
        if (GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL))
            DefSubclassProc(hwnd, msg, wp, lp);
        draw_themed_edit_frame(hwnd, theme, dpi > 0 ? dpi : 96, surface_bg, &state->painter);
        return 0;
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE) {
        const auto result = DefSubclassProc(hwnd, msg, wp, lp);
        if (IsWindow(hwnd)) RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
        return result;
    }
    if (is_combo && (msg == CB_SETCURSEL || msg == CB_RESETCONTENT || msg == WM_LBUTTONUP ||
                     msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED || msg == WM_SETTEXT)) {
        const auto result = DefSubclassProc(hwnd, msg, wp, lp);
        if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
        return result;
    }
    if (is_combo && (msg == WM_PAINT || msg == WM_PRINTCLIENT)) {
        PAINTSTRUCT ps{};
        const HDC dc = msg == WM_PAINT ? BeginPaint(hwnd, &ps) : reinterpret_cast<HDC>(wp);
        if (dc) {
            const auto font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
            draw_themed_combo(hwnd, dc, font, theme, dpi > 0 ? dpi : 96, surface_bg, &state->painter);
        }
        if (msg == WM_PAINT) EndPaint(hwnd, &ps);
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

struct ModernDialogState {
    Appearance appearance{Appearance::System};
    SurfaceStyle style{SurfaceStyle::Classic};
    int primary_id{IDOK};
    HBRUSH bg_brush{};
    HBRUSH card_brush{};
    HBRUSH input_brush{};
    UiControlPainter painter;

    ~ModernDialogState() {
        if (bg_brush) DeleteObject(bg_brush);
        if (card_brush) DeleteObject(card_brush);
        if (input_brush) DeleteObject(input_brush);
    }

    void refresh_brushes(const UiTheme& theme) {
        if (bg_brush) { DeleteObject(bg_brush); bg_brush = nullptr; }
        if (card_brush) { DeleteObject(card_brush); card_brush = nullptr; }
        if (input_brush) { DeleteObject(input_brush); input_brush = nullptr; }
        if (!theme.contrast) {
            bg_brush = CreateSolidBrush(to_colorref(theme.canvas_bg));
            card_brush = CreateSolidBrush(to_colorref(theme.card_bg));
            input_brush = CreateSolidBrush(to_colorref(theme.input_bg));
        }
    }
};

LRESULT CALLBACK modern_dialog_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* state = reinterpret_cast<ModernDialogState*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, modern_dialog_proc, id);
        delete state;
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (!state) return DefSubclassProc(hwnd, msg, wp, lp);
    const auto theme = UiTheme::load(state->appearance, state->style);
    if (theme.contrast) return DefSubclassProc(hwnd, msg, wp, lp);

    if (msg == WM_ERASEBKGND) {
        RECT r{};
        GetClientRect(hwnd, &r);
        if (state->bg_brush) {
            const auto dc = reinterpret_cast<HDC>(wp);
            FillRect(dc, &r, state->bg_brush);
            const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
            const int eff_dpi = dpi > 0 ? dpi : 96;
            const int pad = MulDiv(4, eff_dpi, 96);
            for (HWND child = GetWindow(hwnd, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                if (!IsWindowVisible(child) || !class_is(child, WC_EDITW)) continue;
                if (!(GetWindowLongPtrW(child, GWL_STYLE) & ES_MULTILINE)) continue;
                RECT cr{};
                if (!GetWindowRect(child, &cr)) continue;
                MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&cr), 2);
                InflateRect(&cr, pad, pad);
                draw_themed_card(dc, cr, 8.0f, theme, eff_dpi, theme.canvas_bg, &state->painter, false);
            }
            return 1;
        }
    } else if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORBTN) {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto ctrl = reinterpret_cast<HWND>(lp);
        const bool is_edit = ctrl && class_is(ctrl, WC_EDITW);
        const bool is_multi = is_edit && (GetWindowLongPtrW(ctrl, GWL_STYLE) & ES_MULTILINE) != 0;
        SetTextColor(dc, to_colorref(ctrl && !IsWindowEnabled(ctrl) ? theme.ink_muted : theme.ink_primary));
        const COLORREF bk = is_multi ? to_colorref(theme.card_bg) : to_colorref(is_edit ? theme.input_bg : theme.canvas_bg);
        SetBkColor(dc, bk);
        if (is_multi) return reinterpret_cast<LRESULT>(state->card_brush ? state->card_brush : state->input_brush);
        return reinterpret_cast<LRESULT>(is_edit && state->input_brush ? state->input_brush : state->bg_brush);
    } else if (msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX) {
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto ctrl = reinterpret_cast<HWND>(lp);
        const bool is_multi = ctrl && class_is(ctrl, WC_EDITW) && (GetWindowLongPtrW(ctrl, GWL_STYLE) & ES_MULTILINE) != 0;
        SetTextColor(dc, to_colorref(theme.ink_primary));
        SetBkColor(dc, to_colorref(is_multi ? theme.card_bg : theme.input_bg));
        if (is_multi && state->card_brush) return reinterpret_cast<LRESULT>(state->card_brush);
        return reinterpret_cast<LRESULT>(state->input_brush ? state->input_brush : state->bg_brush);
    } else if (msg == WM_NOTIFY && lp) {
        const auto& hdr = *reinterpret_cast<const NMHDR*>(lp);
        if (hdr.code == NM_CUSTOMDRAW) {
            const auto& draw = *reinterpret_cast<const NMCUSTOMDRAW*>(lp);
            const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
            const int eff_dpi = dpi > 0 ? dpi : 96;
            if (class_is(hdr.hwndFrom, TRACKBAR_CLASSW)) {
                const auto res = draw_themed_trackbar_cd(draw, theme, eff_dpi, theme.canvas_bg, &state->painter);
                if (res != CDRF_DODEFAULT) return res;
            } else if (draw.dwDrawStage == CDDS_PREPAINT && class_is(hdr.hwndFrom, WC_BUTTONW)) {
                const auto font = reinterpret_cast<HFONT>(SendMessageW(hdr.hwndFrom, WM_GETFONT, 0, 0));
                const bool primary = static_cast<int>(hdr.idFrom) == state->primary_id;
                if (draw_themed_button_cd(draw, font, theme, eff_dpi, theme.canvas_bg, primary, false, UiGlyph::None, &state->painter))
                    return CDRF_SKIPDEFAULT;
            }
        }
    } else if (msg == WM_THEMECHANGED || msg == WM_SYSCOLORCHANGE) {
        apply_window_chrome(hwnd, state->appearance, state->style, SurfaceRole::Window);
        state->refresh_brushes(theme);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

} // namespace

int combo_caption_width(HWND combo, int dpi) {
    if (!combo) return 0;
    const auto dc = GetDC(combo);
    if (!dc) return 0;
    const auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0)));
    wchar_t caption[512]{};
    const int count = GetWindowTextW(combo, caption, static_cast<int>(std::size(caption)));
    SIZE extent{};
    GetTextExtentPoint32W(dc, caption, count, &extent);
    if (old) SelectObject(dc, old);
    ReleaseDC(combo, dc);
    const auto u = [dpi](int v) { return MulDiv(v, dpi, 96); };
    return static_cast<int>(extent.cx) + u(9) + u(24) + u(2);
}

void install_modern_combo_subclass(HWND combo, Appearance appearance, SurfaceStyle style, bool on_card, ControlPalette palette) {
    if (!combo) return;
    DWORD_PTR existing{};
    if (GetWindowSubclass(combo, modern_control_proc, modern_control_subclass_id, &existing)) {
        reinterpret_cast<ModernControlState*>(existing)->palette = palette;
        update_modern_control_theme(combo, appearance, style, on_card);
        return;
    }
    auto* state = new ModernControlState{appearance, style, on_card, palette, {}};
    if (!SetWindowSubclass(combo, modern_control_proc, modern_control_subclass_id, reinterpret_cast<DWORD_PTR>(state))) {
        delete state;
        return;
    }
    apply_dark_scrollbars(combo, appearance, style);
    RedrawWindow(combo, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
}

void install_modern_edit_subclass(HWND edit, Appearance appearance, SurfaceStyle style, bool on_card, ControlPalette palette) {
    if (!edit) return;
    DWORD_PTR existing{};
    if (GetWindowSubclass(edit, modern_control_proc, modern_control_subclass_id, &existing)) {
        reinterpret_cast<ModernControlState*>(existing)->palette = palette;
        update_modern_control_theme(edit, appearance, style, on_card);
        return;
    }
    auto* state = new ModernControlState{appearance, style, on_card, palette, {}};
    if (!SetWindowSubclass(edit, modern_control_proc, modern_control_subclass_id, reinterpret_cast<DWORD_PTR>(state))) {
        delete state;
        return;
    }
    apply_dark_scrollbars(edit, appearance, style);
    RedrawWindow(edit, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
}

void update_modern_control_theme(HWND control, Appearance appearance, SurfaceStyle style, bool on_card) {
    if (!control) return;
    const WPARAM packed = static_cast<WPARAM>(static_cast<int>(appearance) & 0xff) |
                          (static_cast<WPARAM>(static_cast<int>(style) & 0xff) << 8);
    SendMessageW(control, modern_theme_sync_msg, packed, on_card ? 1 : 0);
}

void install_modern_dialog_theme(HWND dialog, Appearance appearance, SurfaceStyle style, int primary_button_id) {
    if (!dialog) return;
    apply_window_chrome(dialog, appearance, style, SurfaceRole::Window);
    const auto theme = UiTheme::load(appearance, style);
    DWORD_PTR existing{};
    if (GetWindowSubclass(dialog, modern_dialog_proc, modern_dialog_subclass_id, &existing)) {
        auto* state = reinterpret_cast<ModernDialogState*>(existing);
        state->appearance = appearance;
        state->style = style;
        state->primary_id = primary_button_id;
        state->refresh_brushes(theme);
    } else {
        auto* state = new ModernDialogState{appearance, style, primary_button_id, nullptr, nullptr, nullptr, {}};
        state->refresh_brushes(theme);
        if (!SetWindowSubclass(dialog, modern_dialog_proc, modern_dialog_subclass_id, reinterpret_cast<DWORD_PTR>(state))) {
            delete state;
            return;
        }
    }
    for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (class_is(child, WC_COMBOBOXW)) install_modern_combo_subclass(child, appearance, style, false);
        else if (class_is(child, WC_EDITW)) {
            if (!theme.contrast && (GetWindowLongPtrW(child, GWL_STYLE) & ES_MULTILINE)) {
                SetWindowLongPtrW(child, GWL_STYLE, GetWindowLongPtrW(child, GWL_STYLE) & ~WS_BORDER);
                SetWindowLongPtrW(child, GWL_EXSTYLE, GetWindowLongPtrW(child, GWL_EXSTYLE) & ~WS_EX_CLIENTEDGE);
                SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
                const int dpi = static_cast<int>(GetDpiForWindow(child));
                const int pad = MulDiv(4, dpi > 0 ? dpi : 96, 96);
                SendMessageW(child, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
            }
            install_modern_edit_subclass(child, appearance, style, false);
        }
        else if (class_is(child, WC_LISTVIEWW)) apply_dark_scrollbars(child, appearance, style);
    }
    RedrawWindow(dialog, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
}

namespace {

struct ThemedMenuItem {
    uint32_t magic{themed_menu_magic};
    UINT command{};
    std::wstring label;
    std::wstring shortcut;
    bool separator{};
    bool submenu{};
    HBITMAP bitmap{};
    int bitmap_w{};
    int bitmap_h{};
};

struct ThemedMenuContext {
    UiTheme theme{};
    PopupMenuGlyph glyph{};
    Graphics glyph_graphics;
    int dpi{96};
    HFONT font{};
    HFONT shortcut_font{};
    HBRUSH bg_brush{};
    UiControlPainter painter;
    std::deque<ThemedMenuItem> items;

    ~ThemedMenuContext() {
        if (font) DeleteObject(font);
        if (shortcut_font) DeleteObject(shortcut_font);
        if (bg_brush) DeleteObject(bg_brush);
    }

    int u(int value) const { return MulDiv(value, dpi, 96); }

    bool is_ours(ULONG_PTR raw) const {
        if (!raw) return false;
        const auto* ptr = reinterpret_cast<const ThemedMenuItem*>(raw);
        for (const auto& entry : items) {
            if (&entry == ptr) return entry.magic == themed_menu_magic;
        }
        return false;
    }

    void prepare_menu(HMENU menu) {
        if (!menu) return;
        if (bg_brush) {
            MENUINFO mi{};
            mi.cbSize = sizeof(mi);
            mi.fMask = MIM_BACKGROUND;
            mi.hbrBack = bg_brush;
            SetMenuInfo(menu, &mi);
        }
        const int count = GetMenuItemCount(menu);
        for (int i = 0; i < count; ++i) {
            MENUITEMINFOW probe{};
            probe.cbSize = sizeof(probe);
            probe.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_BITMAP | MIIM_DATA | MIIM_STRING;
            if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &probe)) continue;
            if ((probe.fType & MFT_OWNERDRAW) && is_ours(probe.dwItemData)) {
                if (probe.hSubMenu) prepare_menu(probe.hSubMenu);
                continue;
            }
            if (probe.fType & MFT_OWNERDRAW) continue;

            std::wstring text;
            if (probe.cch > 0 && !(probe.fType & MFT_SEPARATOR)) {
                text.resize(static_cast<size_t>(probe.cch) + 1);
                MENUITEMINFOW text_info{};
                text_info.cbSize = sizeof(text_info);
                text_info.fMask = MIIM_STRING;
                text_info.dwTypeData = text.data();
                text_info.cch = static_cast<UINT>(text.size());
                if (GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &text_info)) text.resize(text_info.cch);
                else text.clear();
            }

            ThemedMenuItem entry{};
            entry.command = probe.wID;
            entry.separator = (probe.fType & MFT_SEPARATOR) != 0;
            entry.submenu = probe.hSubMenu != nullptr;
            if (!entry.separator) {
                const auto tab = text.find(L'\t');
                if (tab != std::wstring::npos) {
                    entry.label = text.substr(0, tab);
                    entry.shortcut = text.substr(tab + 1);
                } else {
                    entry.label = std::move(text);
                }
                if (probe.hbmpItem && reinterpret_cast<intptr_t>(probe.hbmpItem) > 12) {
                    BITMAP bm{};
                    if (GetObjectW(probe.hbmpItem, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                        entry.bitmap = probe.hbmpItem;
                        entry.bitmap_w = bm.bmWidth;
                        entry.bitmap_h = bm.bmHeight;
                    }
                }
            }
            items.push_back(std::move(entry));
            auto* stored = &items.back();

            MENUITEMINFOW update{};
            update.cbSize = sizeof(update);
            update.fMask = MIIM_FTYPE | MIIM_DATA | MIIM_BITMAP | (stored->separator ? MIIM_STATE : 0u);
            update.fType = (probe.fType & ~(MFT_SEPARATOR | MFT_STRING)) | MFT_OWNERDRAW;
            update.fState = probe.fState | (stored->separator ? MFS_DISABLED : 0u);
            update.hbmpItem = nullptr;
            update.dwItemData = reinterpret_cast<ULONG_PTR>(stored);
            SetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &update);

            if (probe.hSubMenu) prepare_menu(probe.hSubMenu);
        }
    }

    void measure(MEASUREITEMSTRUCT& mis) const {
        if (!is_ours(mis.itemData)) return;
        const auto& item = *reinterpret_cast<const ThemedMenuItem*>(mis.itemData);
        if (item.separator) {
            mis.itemWidth = static_cast<UINT>(u(80));
            mis.itemHeight = static_cast<UINT>(u(9));
            return;
        }
        const HDC dc = GetDC(nullptr);
        SIZE label_sz{}, shortcut_sz{};
        if (dc) {
            const auto old = SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
            if (!item.label.empty()) {
                RECT rc{};
                DrawTextW(dc, item.label.c_str(), static_cast<int>(item.label.size()), &rc,
                          DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                label_sz = {rc.right - rc.left, rc.bottom - rc.top};
            }
            if (!item.shortcut.empty()) {
                SelectObject(dc, shortcut_font ? shortcut_font : (font ? font : GetStockObject(DEFAULT_GUI_FONT)));
                RECT rc{};
                DrawTextW(dc, item.shortcut.c_str(), static_cast<int>(item.shortcut.size()), &rc,
                          DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
                shortcut_sz = {rc.right - rc.left, rc.bottom - rc.top};
            }
            SelectObject(dc, old);
            ReleaseDC(nullptr, dc);
        }
        const int left_pad = item.bitmap ? (u(10) + item.bitmap_w + u(10)) : u(glyph ? 34 : 26);
        const int shortcut_pad = shortcut_sz.cx > 0 ? (u(22) + shortcut_sz.cx) : 0;
        const int right_pad = item.submenu ? u(16) : u(6);
        mis.itemWidth = static_cast<UINT>(std::max(u(120), left_pad + static_cast<int>(label_sz.cx) + shortcut_pad + right_pad));
        mis.itemHeight = static_cast<UINT>(item.bitmap ? std::max(u(38), item.bitmap_h + u(8)) : std::max(u(28), static_cast<int>(label_sz.cy) + u(10)));
    }

    void draw(const DRAWITEMSTRUCT& dis) {
        if (!is_ours(dis.itemData)) return;
        const auto& item = *reinterpret_cast<const ThemedMenuItem*>(dis.itemData);
        const HDC dc = dis.hDC;
        const RECT& rc = dis.rcItem;
        const float scale = dpi / 96.0f;
        const D2D1_COLOR_F bg = composite_over(theme.card_bg, theme.canvas_bg);
        const bool disabled = (dis.itemState & (ODS_GRAYED | ODS_DISABLED)) != 0;
        const bool selected = !disabled && !item.separator && (dis.itemState & ODS_SELECTED) != 0;
        const bool checked = !item.separator && (dis.itemState & ODS_CHECKED) != 0;

        if (auto* target = painter.begin(dc, rc, glyph_graphics.d2d.Get())) {
            target->Clear(bg);
            auto* br = painter.brush(bg);
            const float w = static_cast<float>(rc.right - rc.left);
            const float h = static_cast<float>(rc.bottom - rc.top);
            if (item.separator) {
                const float y = std::floor(h * 0.5f) + 0.5f;
                br->SetColor(theme.divider);
                target->DrawLine(D2D1::Point2F(10.0f * scale, y), D2D1::Point2F(w - 10.0f * scale, y),
                                 br, std::max(1.0f, 1.0f * scale));
            } else {
                if (selected) {
                    const float pad_x = 4.0f * scale, pad_y = 1.5f * scale;
                    const float cr = 5.0f * scale;
                    const D2D1_COLOR_F hover_bg = theme.dark ? blend(theme.control_hover, theme.accent, 0.22f)
                                                             : blend(theme.hover_fill, theme.accent, 0.14f);
                    br->SetColor(hover_bg);
                    target->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(pad_x, pad_y, w - pad_x, h - pad_y), cr, cr), br);
                }
                if (checked && !item.bitmap) {
                    const float sz = 11.0f * scale;
                    const float cx = (glyph ? 18.0f : 14.0f) * scale;
                    const float cy = h * 0.5f;
                    draw_ui_glyph(*target, br, painter.round_stroke(), UiGlyph::Check,
                                  D2D1::RectF(cx - sz * 0.5f, cy - sz * 0.5f, cx + sz * 0.5f, cy + sz * 0.5f),
                                  disabled ? theme.ink_muted : theme.accent, std::max(1.4f, 1.5f * scale));
                } else if (glyph && !item.bitmap && (item.command || item.submenu)) {
                    // Keep one geometry cache only for the lifetime of this popup.
                    if (!glyph_graphics.d2d) target->GetFactory(glyph_graphics.d2d.GetAddressOf());
                    try {
                        Painter pen(*target, glyph_graphics);
                        glyph(pen, painter.round_stroke(), item.command, item.submenu,
                              {u(18), static_cast<int>((rc.bottom - rc.top) / 2)}, scale,
                              disabled ? theme.ink_muted : (selected ? theme.ink_primary : theme.ink_secondary));
                    } catch (...) {
                        // A failed brush/path allocation must leave the native command operable.
                    }
                }
                if (item.submenu) {
                    const float cx = w - 12.0f * scale;
                    const float cy = h * 0.5f;
                    const float dx = 2.6f * scale, dy = 4.2f * scale;
                    br->SetColor(disabled ? theme.ink_muted : (selected ? theme.ink_primary : theme.ink_secondary));
                    target->DrawLine(D2D1::Point2F(cx - dx * 0.5f, cy - dy), D2D1::Point2F(cx + dx, cy),
                                     br, std::max(1.25f, 1.3f * scale), painter.round_stroke());
                    target->DrawLine(D2D1::Point2F(cx + dx, cy), D2D1::Point2F(cx - dx * 0.5f, cy + dy),
                                     br, std::max(1.25f, 1.3f * scale), painter.round_stroke());
                }
            }
            painter.end();
        } else if (bg_brush) {
            FillRect(dc, &rc, bg_brush);
        }

        if (item.separator) return;

        const int saved = SaveDC(dc);
        SetBkMode(dc, TRANSPARENT);
        int text_left = rc.left + u(glyph ? 36 : 28);
        if (item.bitmap) {
            const HDC mem = CreateCompatibleDC(dc);
            if (mem) {
                const auto old_bmp = SelectObject(mem, item.bitmap);
                const int bx = rc.left + u(10);
                const int by = rc.top + std::max(0, (static_cast<int>(rc.bottom - rc.top) - item.bitmap_h) / 2);
                BitBlt(dc, bx, by, item.bitmap_w, item.bitmap_h, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old_bmp);
                DeleteDC(mem);
                const HPEN pen = CreatePen(PS_SOLID, 1, to_colorref(composite_over(theme.border_strong, bg)));
                const HBRUSH hollow = static_cast<HBRUSH>(GetStockObject(HOLLOW_BRUSH));
                if (pen && hollow) {
                    const auto op = SelectObject(dc, pen);
                    const auto ob = SelectObject(dc, hollow);
                    Rectangle(dc, bx, by, bx + item.bitmap_w, by + item.bitmap_h);
                    SelectObject(dc, op);
                    SelectObject(dc, ob);
                }
                if (pen) DeleteObject(pen);
            }
            text_left = rc.left + u(10) + item.bitmap_w + u(10);
        }

        const int right_limit = rc.right - (item.submenu ? u(24) : u(14));
        if (!item.label.empty()) {
            SelectObject(dc, font ? font : GetStockObject(DEFAULT_GUI_FONT));
            SetTextColor(dc, to_colorref(disabled ? theme.ink_muted : theme.ink_primary));
            RECT label_rc{text_left, rc.top, right_limit, rc.bottom};
            DrawTextW(dc, item.label.c_str(), static_cast<int>(item.label.size()), &label_rc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
        if (!item.shortcut.empty()) {
            SelectObject(dc, shortcut_font ? shortcut_font : (font ? font : GetStockObject(DEFAULT_GUI_FONT)));
            SetTextColor(dc, to_colorref(disabled ? theme.ink_muted : (selected ? theme.ink_primary : theme.ink_secondary)));
            RECT sc_rc{text_left, rc.top, right_limit, rc.bottom};
            DrawTextW(dc, item.shortcut.c_str(), static_cast<int>(item.shortcut.size()), &sc_rc,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        RestoreDC(dc, saved);

        // Prevent Windows from overpainting its light-mode black submenu arrow on top of our themed chevron.
        if (item.submenu) {
            ExcludeClipRect(dc, rc.right - u(22), rc.top, rc.right, rc.bottom);
        }
    }
};

LRESULT CALLBACK themed_menu_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* ctx = reinterpret_cast<ThemedMenuContext*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, themed_menu_proc, id);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (!ctx) return DefSubclassProc(hwnd, msg, wp, lp);
    if (msg == WM_INITMENUPOPUP) {
        const LRESULT res = DefSubclassProc(hwnd, msg, wp, lp);
        ctx->prepare_menu(reinterpret_cast<HMENU>(wp));
        return res;
    }
    if (msg == WM_MEASUREITEM && lp) {
        auto& mis = *reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (mis.CtlType == ODT_MENU && ctx->is_ours(mis.itemData)) {
            ctx->measure(mis);
            return TRUE;
        }
    }
    if (msg == WM_DRAWITEM && lp) {
        const auto& dis = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (dis.CtlType == ODT_MENU && ctx->is_ours(dis.itemData)) {
            ctx->draw(dis);
            return TRUE;
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

} // namespace

UINT track_themed_popup_menu(HMENU menu, UINT flags, int x, int y, HWND owner,
                             Appearance appearance, SurfaceStyle style, PopupMenuOptions options) {
    if (!menu || !owner) return 0;
    const auto theme = UiTheme::load(appearance, style);
    TPMPARAMS placement{sizeof(TPMPARAMS), options.exclude};
    auto* constraints = IsRectEmpty(&placement.rcExclude) ? nullptr : &placement;
    if (theme.contrast) {
        return static_cast<UINT>(TrackPopupMenuEx(menu, flags, x, y, owner, constraints));
    }
    ThemedMenuContext ctx{};
    ctx.theme = theme;
    ctx.glyph = std::move(options.glyph);
    const int pt_dpi = monitor_dpi({x, y});
    if (pt_dpi > 0) ctx.dpi = pt_dpi;
    else if (const UINT w_dpi = GetDpiForWindow(owner); w_dpi > 0) ctx.dpi = static_cast<int>(w_dpi);
    ctx.font = CreateFontW(-ctx.u(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, ui_font_family(options.chinese));
    ctx.shortcut_font = CreateFontW(-ctx.u(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    ctx.bg_brush = CreateSolidBrush(to_colorref(composite_over(theme.card_bg, theme.canvas_bg)));
    ctx.prepare_menu(menu);

    const bool subclassed = SetWindowSubclass(owner, themed_menu_proc, themed_menu_subclass_id, reinterpret_cast<DWORD_PTR>(&ctx)) != FALSE;
    const auto selected = static_cast<UINT>(TrackPopupMenuEx(menu, flags, x, y, owner, constraints));
    if (subclassed && IsWindow(owner)) RemoveWindowSubclass(owner, themed_menu_proc, themed_menu_subclass_id);
    return selected;
}

} // namespace wsnip::win
