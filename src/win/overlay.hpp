#pragma once

#include "core/backdrop_beautifier.hpp"
#include "core/external_copy_guard.hpp"
#include "core/pixel_caliper.hpp"
#include "core/snap_glide.hpp"
#include "core/visual_snap.hpp"
#include "win/annotation_canvas.hpp"
#include "win/annotation_viewport.hpp"
#include "win/barcode_actions.hpp"
#include "win/control_probe.hpp"
#include "win/preferences.hpp"
#include "win/ocr_engine.hpp"
#include "win/screen.hpp"
#include "win/screenshot_translation.hpp"
#include "win/selection_view.hpp"
#include "win/window_capture.hpp"

#include <memory>
#include <mutex>
#include <oleacc.h>
#include <thread>

namespace wsnip::win {

enum class Output { Copy, CopyWithPath, Pin, PinAndEdit, Shelve, Save, SaveAs, Apply, Scroll, Record, Rotate, Flip,
                    Ocr, Formula, Translate, SilentOcr };

struct SelectionResult {
    Output action;
    Image image;
    Rect region;
    bool alternate{};
    std::optional<ScreenshotTranslationReview> translation{};
    bool scrolling_capture{};
    std::optional<AnnotationCanvas> pin_canvas{};
    Rect pin_crop{}; // Source pixels, independent of the editor window and scroll position.
    std::filesystem::path save_folder{}; // Per-capture choice, never replaces the default folder.
};

struct AnnotationEdit {
    Output action;
    AnnotationCanvas canvas;
};

struct InlineEditor {
    HWND parent{};
    bool source{};
    bool transformed{};
    explicit operator bool() const { return parent != nullptr; }
};

class Overlay {
public:
    enum class CaptureResult { Ready, NoImage, WindowFailed };
    Overlay(HWND host, Rect screen, std::vector<WindowCandidate> windows,
            Preferences& preferences, bool pin_on_enter, std::optional<Output> start_action = {});
    Overlay(HWND host, Rect screen, AnnotationCanvas canvas, Preferences& preferences, Rect viewport, bool crop);
    Overlay(HWND host, Preferences& preferences, AnnotationCanvas canvas);
    ~Overlay();
    CaptureResult open_capture();
    bool open(Rect initial = {}, InlineEditor inline_editor = {});
    void set_reverse_language_recorder(std::string fallback_app_key,
                                       std::function<void(std::string_view, std::string_view)> recorder) {
        fallback_app_key_ = std::move(fallback_app_key);
        record_source_language_ = std::move(recorder);
    }
    void set_last_region(Rect region) { last_region_ = local(region); }
    std::optional<SelectionResult> take_result() { return std::move(result_); }
    std::optional<AnnotationEdit> take_edit() { return std::move(edit_); }
    HWND window() const { return hwnd_; }
    void pin_current_selection();
    bool consume_registered_shortcut(Hotkey shortcut);
    bool route(MSG& message);

private:
    Rect create_window(InlineEditor inline_editor);
    void present(Rect frame, Rect initial);
    enum class SnapLayer { Control, Window, Display, Desktop, Count };
    enum class Drag { None, MakeSelection, MoveSelection, ResizeSelection, Draw, MoveMark, ResizeMark, Erase, MoveToolbar, Thickness };
    enum class EndpointHandle { None, From, To, CurveAnchor, CurveInsert, TextTail };
    static constexpr UINT redaction_done = WM_APP + 21;
    static constexpr UINT translation_done = WM_APP + 56;
    static constexpr UINT control_probe_done = WM_APP + 57;
    static constexpr UINT isolated_window_done = WM_APP + 58;
    static constexpr UINT viewport_render_done = WM_APP + 59;
    static constexpr UINT translation_progress = WM_APP + 60;
    static constexpr UINT_PTR redaction_status_timer = 1;
    static constexpr UINT_PTR barcode_scan_timer = 2;
    static constexpr UINT_PTR visual_snap_timer = 3;
    static constexpr UINT_PTR control_dwell_timer = 4;
    static constexpr UINT_PTR window_status_timer = 5;
    static constexpr UINT_PTR snap_glide_timer = 6;

    struct BarcodeJob;
    struct BarcodeBadge {
        BarcodeHit hit;
        BarcodePayload payload;
        bool dismissed{};
    };
    struct SnapProbeResult { Point point; Rect match; };

    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK dispatch_edit(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK copy_guard_keyboard_hook(int, WPARAM, LPARAM);
    void install_copy_guard();
    void remove_copy_guard();
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void paint();
    void paint_area(ID2D1HwndRenderTarget& target, Rect clip);
    void paint_tip(Painter& pen, Point cursor);
    std::wstring toolbar_label(Item item) const;
    void announce_focus() const;
    void set_toolbar_focus(std::optional<Item> item);
    void refresh_toolbar_focus();
    bool toolbar_direction(UINT key, bool repeated);
    Point image_point(Point window_point) const;
    Point window_point(Point image_point) const;
    Rect window_rect(Rect image_rect) const;
    int image_units(int units) const;
    void invalidate(Rect area);
    Rect ui_bounds() const;
    void refresh_layout();
    void position_toolbar(std::optional<Point> top_right);
    void annotation_changed();
    bool scrollable() const { return !viewport_frame_.empty(); }
    bool scaled_canvas() const { return embedded_ || scrollable(); }
    bool vertical_viewport() const { return frozen_->height() >= frozen_->width(); }
    void layout_viewport();
    bool prepare_viewport_bitmap(ID2D1RenderTarget& target);
    void style_viewport_title() const;
    void scroll_viewport(int position);
    void viewport_scroll_command(unsigned command);
    bool viewport_key(UINT key);
    void finish_pin_output(Output action);
    void complete_viewport_render();
    void update_selection(Rect value, bool confirm_capture = false);
    void update_snap(Point local, bool verify = false, bool tier_change = false);
    void stop_snap_timer();
    void stop_snap_glide();
    void advance_snap_glide();
    Rect snap_display_rect() const;
    bool reduce_motion_enabled() const;
    void cycle_backdrop(bool reverse = false);
    void show_backdrop_menu(Point anchor);
    void show_save_menu();
    void stop_control_dwell();
    void schedule_control_dwell(const ControlProbeRequest& request);
    void start_control_probe();
    void complete_control_probe(WPARAM serial);
    void reset_snap();
    void cycle_snap_layer(bool previous, Point local);
    const wchar_t* snap_layer_label() const;
    Rect snap_at(Point local, bool verify);
    const WindowCandidate* candidate_at(Point local) const;
    Rect window_at(Point local) const;
    void press(Point local, bool double_click);
    void move(Point local);
    void release(Point local);
    void cancel_drag();
    void step_back();
    static INT_PTR CALLBACK radius_dialog_message(HWND, UINT, WPARAM, LPARAM);
    int effective_radius() const;
    int radius_for(Rect region) const;
    void refresh_rounded_geometry(Rect active, int radius);
    void toggle_radius_dialog(bool reset);
    void set_radius_percent(int value);
    void close_radius_dialog();
    void remember_radius_percent();
    bool selecting_region() const;
    bool screenshot_canvas() const { return !embedded_ && !editing_pin_; }
    const CanvasKeys& canvas_keys() const { return screenshot_canvas() ? prefs_.canvas_keys : default_canvas_keys; }
    bool accepts_alt_canvas_shortcut(std::optional<CanvasAction> action) const;
    void key(UINT key, bool repeated, std::optional<UINT> registered_modifiers = {});
    void act(Item item, bool from_toolbar = false);
    void switch_tool(Tool tool);
    void activate_capture_tool();
    void remember_tool(Tool tool);
    void commit_mark(Mark mark, bool select);
    void adjust_thickness(int delta);
    void preview_thickness(int x);
    void finish_thickness(bool commit);
    void select_mark(std::optional<size_t> index);
    float mark_size(Tool tool, int step) const;
    Mark new_mark(Point origin) const;
    void change_style(StyleField field);
    void measure_text_mark(Mark& mark) const;
    void update_polyline(std::optional<Point> preview = {}, bool shift = false);
    void finish_polyline(bool select = false, bool cancel = false);
    void undo_vertex();
    EndpointHandle hit_mark_endpoint(const Mark& mark, Point p, size_t* index = nullptr) const;
    void begin_text(Point local, std::optional<size_t> existing = {}, std::optional<Point> callout_tail = {});
    void resize_text_editor();
    void end_text(bool accept);
    bool regular_capture() const { return screenshot_canvas() && !start_action_; }
    void refresh_inspection(bool content_changed = false);
    void paint_crosshair(Painter& pen) const;
    void paint_inspection(Painter& pen, Rect clip);
    bool inspection_key(CanvasAction action, bool shift, bool repeated);
    bool escape_inspection();
    bool select_caliper_region();
    bool pick_annotation_color();
    Point inspected_coordinates() const;
    void copy_inspection(bool coordinate);
    void cycle_inspected_color();
    void start_redaction();
    void cancel_redaction();
    void complete_redaction();
    void set_redaction_status(std::wstring text);
    void announce_description() const;
    void schedule_barcode_scan();
    void clear_barcode_scan();
    void advance_barcode_scan();
    bool dragging_mask() const;
    bool has_barcode_actions() const;
    void layout_barcodes();
    void paint_barcodes(Painter& pen) const;
    void activate_barcode(Item item);
    void show_barcode_menu(Item item);
    void apply_barcode_choice(const BarcodeChoice& choice);
    std::wstring barcode_label(Item item) const;
    void confirm_start_action(bool alternate);
    void toggle_translation(bool alternate);
    void start_translation(int language, std::wstring style);
    void stop_translation(bool resume_scan = true);
    void complete_translation(WPARAM generation);
    void receive_translation_progress(WPARAM generation);
    void clear_translation_preview();
    bool showing_translation() const { return tools_.translation_ready || !translation_preview_.empty(); }
    void set_translation_status(const wchar_t* zh, const wchar_t* en);
    void set_translation_status(std::wstring caption);
    void compare_original(bool original);
    void paint_translation(Painter& pen);
    void translation_menu(Point location);
    void translation_key(UINT key, std::optional<CanvasAction> action, bool alt);
    void start_isolated_window(Point probe, bool pin);
    void cancel_isolated_window();
    void complete_isolated_window();
    void set_window_status(std::wstring text);
    std::wstring_view status_caption() const;
    void update_watermark(bool enabled, std::wstring_view text, WatermarkPreset preset, const SYSTEMTIME& date);
    void edit_watermark();
    void finish(std::optional<Output> action, std::optional<bool> alternate = {}, std::filesystem::path save_folder = {});
    void dismiss();
    int dpi() const { return layout_.dpi; }
    Rect local(Rect global) const { return global.offset(-screen_.left, -screen_.top); }
    Point global(Point local_point) const { return {local_point.x + screen_.left, local_point.y + screen_.top}; }
    Rect hit_mark_box() const;
    Point clamped_to_selection(Point p) const;

    HWND host_{};
    HWND hwnd_{};
    Rect screen_;
    std::shared_ptr<const Image> frozen_;
    Image proxy_;
    Rect image_frame_;
    Rect viewport_frame_;
    AnnotationViewport viewport_;
    Rect uploaded_pixels_;
    std::jthread viewport_worker_;
    std::optional<SelectionResult> viewport_result_;
    InlineEditor embedded_;
    std::optional<Rect> crop_before_;
    ComPtr<IAccPropServices> accessibility_;
    Preferences& prefs_;
    bool editing_pin_{};
    bool cropping_pin_{};
    std::optional<Output> start_action_;
    std::optional<Output> invalid_region_;
    std::vector<WindowCandidate> windows_;
    Graphics graphics_;
    WindowSurface surface_;
    EffectBitmaps effects_;
    Palette palette_;
    ToolbarLayout layout_;
    std::optional<Point> toolbar_top_right_, toolbar_before_drag_;
    Point toolbar_grab_offset_{};
    int thickness_before_drag_{}, thickness_wheel_{};
    ToolbarState tools_;
    Document document_;
    Rect selection_;
    const WindowCandidate* selected_window_{};
    Rect tentative_;
    Rect available_;
    Point cursor_{};
    AutoSnapMode snap_mode_{AutoSnapMode::Off};
    AutoSnapMode remembered_snap_mode_{AutoSnapMode::WindowsAndControls};
    bool auto_snap_active() const { return snap_mode_ != AutoSnapMode::Off; }
    std::string fallback_app_key_;
    std::function<void(std::string_view, std::string_view)> record_source_language_;
    std::optional<bool> show_hints_;
    std::optional<bool> magnifier_override_;
    Rect inspection_screen_, magnifier_;
    std::array<Rect, 2> guides_{}, painted_guides_{};
    bool crosshair_{};
    Point inspected_cursor_;
    std::optional<PixelMeasure> ruler_;
    Rect ruler_dirty_;
    std::array<Rect, 2> ruler_badges_;
    int inspection_dpi_{96};
    std::optional<ULONGLONG> color_shift_pressed_;
    bool measuring_{}, relative_position_{}, pointer_on_canvas_{}, tracking_pointer_{};
    SnapLayer snap_layer_{SnapLayer::Control};
    VisualSnapTrail snap_trail_;
    std::optional<SnapProbeResult> snap_probe_;
    bool snap_timer_pending_{};
    SnapSpring snap_spring_{};
    bool snap_glide_active_{};
    double snap_glide_omega_{52.0};
    LONGLONG snap_glide_last_qpc_{};
    Point snap_last_cursor_{};
    LONGLONG snap_last_move_qpc_{};
    double snap_qpc_inv_freq_{};
    BackdropStyle backdrop_{BackdropStyle::None};
    BackdropAspectRatio backdrop_aspect_{BackdropAspectRatio::Auto};
    ControlProbe control_probe_;
    std::optional<ControlProbeRequest> control_dwell_;
    ULONGLONG control_due_{};
    std::optional<ControlProbe::Reply> control_reply_;
    bool ended_{};
    bool update_all_{true};
    Drag drag_{Drag::None};
    struct SelectionClick {
        Point point;
        ULONGLONG released_at{};
        bool pending{}, armed{};
    } selection_click_;
    Point anchor_{};
    Rect before_;
    Rect last_region_;
    Handle handle_{Handle::None};
    EndpointHandle endpoint_handle_{EndpointHandle::None};
    size_t curve_anchor_index_{};
    std::optional<size_t> selected_;
    std::optional<Mark> draft_;
    PolylineDraft polyline_;
    std::optional<Mark> copied_mark_;
    std::vector<Point> sweep_;
    int radius_{};
    int radius_percent_{};
    Rect rounded_bounds_;
    int rounded_radius_{};
    ComPtr<ID2D1RoundedRectangleGeometry> rounded_mask_;
    ComPtr<ID2D1GeometryGroup> rounded_corners_;
    HWND radius_dialog_{};
    CaptureWatermark active_watermark_;
    WatermarkLayout watermark_layout_{};
    HWND editor_{};
    HFONT editor_font_{};
    HBRUSH editor_bg_brush_{};
    COLORREF editor_fg_color_{};
    COLORREF editor_bg_color_{};
    Point text_origin_{};
    std::optional<Point> text_callout_tail_;
    std::optional<size_t> text_index_;
    bool ime_composing_{};
    std::optional<SelectionResult> result_;
    std::optional<AnnotationEdit> edit_;
    Rect redaction_selection_;
    Tool redaction_tool_{Tool::Mosaic};
    uint32_t redaction_color_{0xff000000};
    float redaction_size_{};
    SensitiveScanResult redaction_result_;
    std::wstring redaction_status_;
    std::jthread redaction_worker_;
    ULONGLONG barcode_scan_after_{};
    std::shared_ptr<BarcodeJob> barcode_job_;
    std::vector<BarcodeBadge> barcodes_;
    WPARAM translation_generation_{};
    int target_language_{};
    std::wstring target_style_;
    bool translation_pending_{}, comparing_original_{};
    std::wstring translation_status_;
    ScreenshotTranslation translation_result_;
    GUID translation_service_{};
    std::wstring translation_service_name_;
    std::mutex translation_progress_mutex_;
    ScreenshotTranslationProgress translation_progress_pending_;
    std::vector<TranslationPatch> translation_preview_;
    std::vector<ComPtr<ID2D1Bitmap>> translation_bitmaps_;
    std::jthread translation_worker_;
    Rect window_fallback_;
    bool window_pin_{};
    std::wstring window_status_;
    std::optional<IsolatedWindow> window_capture_;
    std::jthread window_worker_;
    ExternalCopyGuard copy_guard_;
    HHOOK copy_guard_hook_{};
    bool last_c_injected_{};
    ULONGLONG last_c_event_ms_{};
};

} // namespace wsnip::win
