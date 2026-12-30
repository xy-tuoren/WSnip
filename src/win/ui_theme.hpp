#pragma once

#include "win/graphics.hpp"

#include <commctrl.h>
#include <functional>
#include <span>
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

enum class UiGlyph {
    None,
    Pin,
    PinFilled,
    Sun,
    Moon,
    History,
    Book,
    Swap,
    Play,
    Pause,
    Stop,
    StepBack,
    StepForward,
    Undo,
    Redo,
    Split,
    Trash,
    Crop,
    Camera,
    Copy,
    Save,
    Settings,
    Sparkle,
    Reset,
    Refresh,
    VolumeOn,
    VolumeOff,
    Plus,
    Minus,
    ArrowUp,
    ArrowDown,
    Check,
    Close,
    Sliders,
    Keyboard,
    ScanText,
    Processor,
    Folder,
    Edit,
    SystemTheme,
    Help,
    Globe,
    Clipboard,
    Braces,
    Eye,
    EyeOff,
};

bool system_transparency_enabled();
bool windows_11_backdrop_supported();
SurfaceStyle effective_surface_style(SurfaceStyle configured);

// A resizable frame with its title and actions inside the client area.
inline constexpr DWORD integrated_frame = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX |
                                          WS_SYSMENU | WS_CLIPCHILDREN;
LRESULT integrated_client(HWND window, WPARAM wp, LPARAM lp);
LRESULT integrated_hit_test(HWND window, LPARAM lp, int header_height, int dpi);
int integrated_top_inset(int dpi);

// At small sizes GDI's fallback from Segoe UI can select bitmap Chinese glyphs.
constexpr const wchar_t* ui_font_family(bool chinese) {
    return chinese ? L"Microsoft YaHei UI" : L"Segoe UI";
}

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
    static UiTheme result(Appearance appearance, SurfaceStyle style);
    D2D1_COLOR_F opaque_bar() const;
};

// Lightweight on-demand Direct2D-on-HDC painter owned per window/dialog (zero global/idle footprint).
class UiControlPainter {
public:
    UiControlPainter() = default;
    ~UiControlPainter() { reset(); }
    UiControlPainter(const UiControlPainter&) = delete;
    UiControlPainter& operator=(const UiControlPainter&) = delete;

    void reset();
    ID2D1DCRenderTarget* begin(HDC dc, RECT bounds, ID2D1Factory* external_factory = nullptr);
    ID2D1SolidColorBrush* brush(D2D1_COLOR_F fill);
    ID2D1StrokeStyle* round_stroke();
    void end();

private:
    ComPtr<ID2D1Factory> owned_factory_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1StrokeStyle> round_stroke_;
};

// Apply Windows 11/10 native DWM chrome (dark title bar, rounded corners, optional Mica/Acrylic backdrop).
void apply_window_chrome(HWND window, Appearance appearance, SurfaceStyle style, SurfaceRole role, bool small_corners = false);

// Apply dark/light native explorer scrollbars & popup list themes (Win10 1903+ / Win11).
void apply_dark_scrollbars(HWND control, Appearance appearance, SurfaceStyle style = SurfaceStyle::Classic);
void apply_dark_scrollbars(HWND control, const UiTheme& theme);

// Direct2D surface primitives matching MSnip's Daylight Porcelain / Carbon Dark & Frosted / Glass aesthetics.
void paint_porcelain_panel(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale, bool draw_shadow = true);
void paint_primary_cta(Painter& pen, Rect bounds, float radius, const UiTheme& theme, bool hovered, bool pressed, float scale);
void paint_surface_card(Painter& pen, Rect bounds, float radius, const UiTheme& theme, float scale);
void paint_toggle_switch(Painter& pen, Rect bounds, bool on, bool hovered, bool focused, const UiTheme& theme, float scale);
void paint_badge_pill(Painter& pen, Rect bounds, std::wstring_view text, float font_size, const UiTheme& theme, bool accented, float scale);

// Minimalist Direct2D vector icons (SF Symbols / MSnip stroke weight & geometry).
void draw_ui_glyph(ID2D1RenderTarget& target, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* stroke,
                   UiGlyph glyph, D2D1_RECT_F box, D2D1_COLOR_F color, float stroke_width);

COLORREF to_colorref(D2D1_COLOR_F value);
void draw_theme_divider(HDC dc, RECT line, const UiTheme& theme, D2D1_COLOR_F background);

// Shared antialiased Direct2D-backed Win11 control renderers (preserve native HWND, MSAA, keyboard & High Contrast).
bool draw_tool_glyph_cd(const NMCUSTOMDRAW& draw, const UiTheme& theme, int dpi, D2D1_COLOR_F background,
                        UiGlyph glyph, bool active, UiControlPainter& painter);

bool draw_themed_button_cd(const NMCUSTOMDRAW& draw, HFONT font, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, bool primary = false, bool active = false,
                           UiGlyph glyph = UiGlyph::None, UiControlPainter* painter = nullptr,
                           bool segmented_item = false, const wchar_t* display_title = nullptr);

LRESULT draw_themed_trackbar_cd(const NMCUSTOMDRAW& draw, const UiTheme& theme, int dpi,
                                D2D1_COLOR_F surface_bg, UiControlPainter* painter = nullptr);

void draw_themed_combo(HWND control, HDC dc, HFONT font, const UiTheme& theme, int dpi,
                       D2D1_COLOR_F surface_bg, UiControlPainter* painter = nullptr, UiGlyph leading = UiGlyph::None);

void draw_themed_edit_frame(HWND control, const UiTheme& theme, int dpi,
                            D2D1_COLOR_F surface_bg, UiControlPainter* painter = nullptr);

void draw_themed_updown(HWND control, HDC dc, const UiTheme& theme, int dpi,
                        D2D1_COLOR_F surface_bg, UiControlPainter* painter = nullptr);

struct TabStripState {
    HFONT normal{}, selected{};
    int hover{-1}, pressed{-1};
};

void draw_themed_tab_strip(HWND control, HDC dc, const TabStripState& state, const UiTheme& theme, int dpi,
                           D2D1_COLOR_F surface_bg, std::span<const UiGlyph> glyphs,
                           UiControlPainter& painter);

void draw_themed_card(HDC dc, RECT bounds, float radius_dip, const UiTheme& theme, int dpi,
                      D2D1_COLOR_F outer_bg, UiControlPainter* painter = nullptr, bool draw_shadow = true);

void draw_themed_segmented_track(HDC dc, RECT bounds, float radius_dip, const UiTheme& theme, int dpi,
                                 D2D1_COLOR_F outer_bg, UiControlPainter* painter = nullptr);

// Subclass individual ComboBox / Edit controls or entire Win32 DialogBox windows with modern Win11 styling.
enum class ControlPalette { Standard, Result };
// Width of a closed text-only combo, including the inset and chevron.
int combo_caption_width(HWND combo, int dpi);
void install_modern_combo_subclass(HWND combo, Appearance appearance, SurfaceStyle style, bool on_card = false,
                                   ControlPalette palette = ControlPalette::Standard);
void install_modern_edit_subclass(HWND edit, Appearance appearance, SurfaceStyle style, bool on_card = false,
                                  ControlPalette palette = ControlPalette::Standard);
void update_modern_control_theme(HWND control, Appearance appearance, SurfaceStyle style, bool on_card = false);
void install_modern_dialog_theme(HWND dialog, Appearance appearance, SurfaceStyle style, int primary_button_id = IDOK);

// Display a Win32 popup menu with modern Dark/Light styling (High Contrast falls back to native system rendering).
using PopupMenuGlyph = std::function<void(Painter&, ID2D1StrokeStyle*, UINT command, bool submenu,
                                         Point center, float scale, D2D1_COLOR_F ink)>;
struct PopupMenuOptions {
    PopupMenuGlyph glyph{};
    bool chinese{};
    RECT exclude{};
};
UINT track_themed_popup_menu(HMENU menu, UINT flags, int x, int y, HWND owner,
                             Appearance appearance, SurfaceStyle style, PopupMenuOptions options = {});

} // namespace wsnip::win
