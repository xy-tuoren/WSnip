#pragma once

#include "win/annotation_canvas.hpp"
#include "win/image_text_scan.hpp"
#include "win/pin_glow.hpp"
#include "win/screen.hpp"

#include <functional>
#include <optional>

namespace wsnip::win {

class Pin {
public:
    using Saved = std::function<void(const Pin&, std::filesystem::path)>;
    using CopyImage = std::function<bool(std::shared_ptr<const Image>, bool with_path)>;
    using GlowChanged = std::function<void(int)>;
    Pin(HWND host, Image image, const Preferences& preferences, Saved saved = {}, CopyImage copy_image = {}, GlowChanged glow_changed = {});
    Pin(HWND host, std::shared_ptr<const Image> image, const Preferences& preferences,
        Saved saved = {}, CopyImage copy_image = {}, GlowChanged glow_changed = {});
    ~Pin();
    struct CenterOnMonitor { Point anchor; int offset; };
    bool open(Rect captured, std::optional<int> source_dpi = {}, std::optional<CenterOnMonitor> centered = {});
    HWND window() const { return hwnd_; }
    const Image& image() const { return *image_; }
    std::shared_ptr<const Image> image_snapshot() const { return image_; }
    int source_dpi() const { return source_dpi_; }
    bool passing_mouse() const { return passthrough_; }
    void set_passthrough(bool enabled);
    void reload_glow_preference();
    void show(bool visible);
    AnnotationCanvas annotation_canvas() const;
    size_t retained_pixel_bytes() const;
    void apply_annotations(AnnotationCanvas canvas, Image rendered);
    void apply_crop(Image image, Rect source_region);
    void apply(Image image, std::optional<Rect> screen_frame = {});
    void select_text() { start_text_scan(true); }

private:
    enum class Drag { None, Move, Png, Text };
    enum Action : UINT {
        Copy = 1, Save, SaveAs, Edit, Ocr, Formula, Crop, Rotate, Flip, Pass, GlowOff, Close, CopyText, SelectText,
        Translate, FocusTools, MovePin, CopyPath, GlowLess, GlowMore, GlowDefault, FitScreen, ResetView, HalfOpacity,
        ScanBarcode, CloseAll
    };
    static constexpr UINT text_ready = WM_APP + 1;
    static constexpr UINT_PTR hide_tools_timer = 1;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK dispatch_resize_band(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void paint();
    bool present_alpha();
    void update_window_style(bool reset_layer = false);
    void menu(Point screen);
    void invoke(Action action);
    bool handle_action_key(WPARAM key, LPARAM flags);
    void show_tools(bool keyboard = false);
    void hide_tools();
    void place_tools();
    void defer_hiding_tools();
    void check_tools_pointer();
    void draw_tool(const DRAWITEMSTRUCT& button);
    static LRESULT CALLBACK dispatch_tools(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK dispatch_tool_button(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT tools_message(UINT msg, WPARAM wp, LPARAM lp);
    void zoom(int delta, Point location);
    void size_view(bool fit);
    bool set_view_frame(Rect frame);
    void remember_view_size(bool explicit_size = false);
    Point view_size_at_dpi(int dpi) const;
    void change_display_dpi(int dpi, Rect suggested);
    void set_opacity(int value);
    static Point pointer_location(HWND target, LPARAM position);
    void begin_move_or_resize();
    void drag_to(Point cursor);
    bool nudge(Point delta);
    void note_blank_press(Point client, Point screen, WPARAM flags, DWORD pressed_at);
    void begin_png_drag();
    void replace_image(std::shared_ptr<const Image> next, std::optional<Rect> screen_frame = {});
    void refresh_bitmap();
    Rect capture_bounds() const;
    void update_glow();
    void set_glow_percent(int value);
    void notify_failure(const wchar_t* zh, const wchar_t* en);
    void close();
    void track_text_hover();
    void start_text_scan(bool select_all);
    void finish_text_scan(WPARAM ticket);
    void cancel_text_scan();
    void reset_text();
    void focus_text();
    void text_changed(bool announce);
    void clear_text_selection();
    void paint_text(ID2D1RenderTarget& target, Rect content);
    void paint_text(BgraDib& layer, int stride, Rect content);
    std::optional<size_t> text_hit(Point client, bool nearest = false) const;
    bool near_text(Point client, int margin) const;
    bool handle_text_key(WPARAM key);
    bool copy_selected_text();
    Handle resize_grip(Rect frame, Point pointer) const;

    HWND host_{};
    HWND hwnd_{};
    HWND toolbar_{};
    HWND tooltips_{};
    HWND hovered_tool_{};
    HWND hovered_resize_band_{};
    ComPtr<ID2D1DCRenderTarget> tool_renderer_;
    bool tracking_tools_{};
    bool dragging_from_tools_{};
    std::shared_ptr<const Image> image_;
    std::optional<AnnotationCanvas> annotations_;
    const Preferences& prefs_;
    Saved saved_;
    CopyImage copy_image_;
    GlowChanged glow_changed_;
    Graphics graphics_;
    WindowSurface surface_;
    PinGlow glow_{dispatch_resize_band};
    int glow_percent_{};
    double corner_ratio_{};
    bool alpha_{};
    bool passthrough_{};
    Drag drag_{Drag::None};
    bool closed_{};
    Point anchor_{}, drag_point_{};
    Rect start_;
    Handle grip_{Handle::None};
    struct BlankClick { Point point; DWORD released_at{}; };
    std::optional<BlankClick> last_blank_click_;
    bool blank_press_{};
    bool close_on_release_{};
    std::optional<Point> middle_press_;
    int opacity_{255};
    int opacity_before_passthrough_{255};
    int source_dpi_{};
    int display_dpi_{96};
    Point view_reference_size_{};
    int view_reference_dpi_{96};
    bool setting_view_frame_{};
    ImageText text_;
    std::shared_ptr<ImageTextScan> text_job_;
    ImageTextAccessibility text_accessibility_;
    OcrLanguage text_language_{};
    bool text_hover_tracking_{};
    bool text_scan_attempted_{};
    bool text_select_all_{};
};

} // namespace wsnip::win
