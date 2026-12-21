#pragma once

#include "win/collage_decoration.hpp"
#include "win/collage_sources.hpp"
#include "win/collage_viewer.hpp"
#include "win/overlay.hpp"
#include "win/preferences.hpp"
#include "win/ui_theme.hpp"

#include <commctrl.h>
#include <thread>

namespace wsnip::win {

inline constexpr UINT collage_closed = WM_APP + 42;

class CaptureClipboard;

class CollageStudio {
public:
    using Pin = std::function<bool(Image)>;

    CollageStudio(HWND host, Preferences& preferences, CaptureClipboard& clipboard,
                  std::vector<CollageSource> sources, Pin pin);
    ~CollageStudio();
    bool open();
    void focus();
    bool append_sources(std::vector<CollageSource> sources);
    bool route(MSG& message);
    HWND window() const { return window_; }
    bool closing() const { return closing_; }

private:
    static constexpr UINT work_ready = WM_APP + 43;
    static constexpr UINT_PTR edit_backup_timer = 1;
    enum Control : UINT { Sources = 300, Add, Paste, Remove, Earlier, Later, Layout, Columns, Alignment, Aspect, Background, CustomColor,
                          Gap, Margin, Radius, Shadow, Badge, Watermark, WatermarkText, Scale, Copy, PinResult, Save, Annotate, EditSource, ResetEdits, Inspect, ResetStyle, Last = ResetStyle };
    enum class Work { Idle, Prepare, Preview, Copy, Pin, Save, Inspect, Annotate, AnnotateSource, ApplyEdits, RotateSource, FlipSource };
    static bool source_transform(Work work) { return work == Work::RotateSource || work == Work::FlipSource; }

    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK inspector_dispatch(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK file_drop_target(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK canvas_dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT message, WPARAM wp, LPARAM lp);
    bool controls();
    HWND control(Control id) const { return controls_[id - Sources]; }
    int units(int value) const;
    void layout();
    void layout_inspector();
    void reveal_inspector_focus();
    void scroll_inspector(int position);
    void choose_custom_color();
    void fonts();
    void appearance();
    void paint_canvas();
    void populate_sources(int selected);
    void update_controls();
    void sync_sliders();
    void paint_inspector_bg(HDC dc);
    bool hit_background_swatch(POINT pt);
    void read_options(Control changed);
    void reset_style();
    bool setup_strip();
    static LRESULT CALLBACK strip_dispatch(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK strip_button_dispatch(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT strip_message(HWND list, UINT message, WPARAM wp, LPARAM lp);
    void show_source_actions(int index);
    void drag_source_to(POINT point);
    void cancel_source_gesture();
    void move_source(int from, int to);
    void remove_source();
    void source_menu(POINT where);
    void revert_source();
    void add_files(std::span<const std::filesystem::path> paths);
    void choose_files();
    void paste_sources();
    bool can_add_sources() const;
    void status(const wchar_t* zh, const wchar_t* en);
    void show_dimensions();
    bool enter_annotation(Image image, bool transformed = false);
    bool enter_annotation(AnnotationCanvas canvas);
    bool applying_or_opening_editor() const;
    void edit_source(Work work = Work::AnnotateSource);
    void inspect(bool source);
    void queue_inspection();
    bool apply_annotation_image();
    void settle_annotation();
    void reset_annotation();
    void stash_annotation();
    void clear_annotation_backup();
    void update_plan();
    void dispatch_pending();
    void request_export(Work work, std::shared_ptr<const Image> baked = {});
    void start_work(Work work, CollagePlan plan = {}, std::filesystem::path path = {}, ImageFormat format = ImageFormat::PNG,
                    std::optional<AnnotationEdit> edit = {}, std::shared_ptr<const Image> baked = {});
    void settle_work();
    void close();

    HWND host_;
    Preferences& preferences_;
    CaptureClipboard& clipboard_;
    Pin pin_;
    HWND window_{};
    HWND canvas_{};
    HWND inspector_{};
    HWND status_{};
    HWND card_edit_{}, card_remove_{};
    int card_index_{-1};
    struct SourceGesture {
        int source{-1}, target{-1}, scroll_direction{};
        POINT down{}, last{};
        bool dragging{};
    } gesture_;
    std::array<HWND, Last - Sources + 1> controls_{};
    std::array<HWND, Last - Sources + 1> labels_{};
    std::array<HWND, 4> headings_{};
    std::array<HWND, 3> sliders_{}; // Gap, Margin, Radius fine trackbars synced with edit fields
    Rect swatch_rect_{};
    HFONT font_{};
    HFONT heading_font_{};
    HIMAGELIST thumbnails_{};
    HBRUSH panel_{};
    HBRUSH card_brush_{};
    HBRUSH input_brush_{};
    int dpi_{96};
    int inspector_offset_{};
    int wheel_delta_{};
    Palette palette_{};
    UiTheme theme_{};
    mutable UiControlPainter ui_painter_;
    Graphics graphics_;
    WindowSurface surface_;
    CollageViewer viewer_;
    bool inspect_pending_{};

    std::vector<CollageSource> sources_;
    using Prepared = std::shared_ptr<const PreparedCollageSource>;
    std::vector<Prepared> prepared_;
    std::vector<Prepared> loaded_;
    Prepared pending_source_;
    CollageOptions options_;
    CollageText decoration_;
    std::array<COLORREF, 16> custom_colors_{};
    double export_scale_{1};
    CollagePlan output_plan_;
    Image preview_;
    std::unique_ptr<Overlay> annotator_;
    struct EditedCollage {
        AnnotationCanvas canvas;
        std::shared_ptr<const Image> preview;
        double scale;
    };
    std::shared_ptr<const EditedCollage> annotated_;
    std::shared_ptr<const EditedCollage> discarded_annotation_;
    std::optional<size_t> editing_source_;
    HWND source_edit_trigger_{};
    double editing_scale_{1};
    Output after_apply_{Output::Apply};
    uint64_t revision_{};
    uint64_t work_revision_{};
    UINT_PTR work_id_{};
    bool preview_pending_{};
    bool synchronizing_{};
    bool dialog_open_{};
    bool closing_{};

    Work work_{Work::Idle};
    std::jthread worker_;
    Image rendered_;
    std::shared_ptr<const EditedCollage> pending_annotation_;
    std::shared_ptr<const Image> shared_result_;
    bool saved_{};
    bool worker_failed_{};
    size_t unreadable_{};
    size_t worker_unreadable_{};
};

} // namespace wsnip::win
