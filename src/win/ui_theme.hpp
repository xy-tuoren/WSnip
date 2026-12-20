#pragma once

#include "win/graphics.hpp"

#include <commctrl.h>
#include <string_view>

namespace wsnip::win {

enum class SurfaceStyle : int {
    Classic = 0,
    Frosted = 1,
    Glass = 2,
};

enum class SurfaceRole {
    Window,           // Settings, OCR, Translate, Preview, Collage
    FloatingPanel,    // Shelf, QuickPreview, PinTools, SelectionBar, Toast
    OverlayBar,       // Frozen capture overlay toolbars & floating panels
};

bool system_transparency_enabled();
bool windows_11_backdrop_supported();
SurfaceStyle effective_surface_style(SurfaceStyle configured);

struct UiTheme {
    D2D1_COLOR_F canvas_bg{};
    D2D1_COLOR_F bar_bg{};
    D2D1_COLOR_F card_bg{};
    D2D1_COLOR_F control_bg{};
    D2D1_COLOR_F control_hover{};
    D2D1_COLOR_F seg_track_bg{};
    D2D1_COLOR_F seg_active_bg{};
    D2D1_COLOR_F switch_off_bg{};
    D2D1_COLOR_F input_bg{};
    D2D1_COLOR_F porcelain_top{};
    D2D1_COLOR_F porcelain_bottom{};
    D2D1_COLOR_F porcelain_specular{};
    D2D1_COLOR_F hover_fill{};
    D2D1_COLOR_F active_soft_fill{};
    D2D1_COLOR_F border_hairline{};
    D2D1_COLOR_F border_strong{};
    D2D1_COLOR_F divider{};
    D2D1_COLOR_F ink_primary{};
    D2D1_COLOR_F ink_secondary{};
    D2D1_COLOR_F ink_muted{};
    D2D1_COLOR_F accent{};
    D2D1_COLOR_F accent_top{};
    D2D1_COLOR_F accent_bottom{};
    D2D1_COLOR_F on_accent{};
    D2D1_COLOR_F success{};
    D2D1_COLOR_F warning{};
    D2D1_COLOR_F danger{};
    bool dark{};
    bool contrast{};
    SurfaceStyle surface{SurfaceStyle::Classic};

    static UiTheme load(Appearance appearance, SurfaceStyle style = SurfaceStyle::Classic);
};

// Apply Windows 11 native DWM chrome (dark title bar, rounded corners, optional Mica/Acrylic backdrop).
void apply_window_chrome(HWND window, Appearance appearance, SurfaceStyle style, SurfaceRole role, bool small_corners = false);

// Direct2D surface primitives matching MSnip's Daylight Porcelain / Carbon Dark & Frosted / Glass aesthetics.
void paint_porcelain_panel(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale, bool draw_shadow = true);
void paint_primary_cta(Painter& pen, Rect bounds, float radius, const UiTheme& theme, bool hovered, bool pressed, float scale);
void paint_surface_card(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale);
void paint_toggle_switch(Painter& pen, Rect bounds, bool on, bool hovered, bool focused, const UiTheme& theme, float scale);
void paint_badge_pill(Painter& pen, Rect bounds, std::wstring_view text, float font_size, const UiTheme& theme, bool accented, float scale);

COLORREF to_colorref(D2D1_COLOR_F value);

// Shared Win11 rounded pill button / checkbox renderer for NM_CUSTOMDRAW (CDDS_PREPAINT).
// Returns false in High Contrast or for unsupported button types so Windows draws natively.
bool draw_themed_button_cd(const NMCUSTOMDRAW& draw, HFONT font, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, bool primary = false, bool active = false);

} // namespace wsnip::win
