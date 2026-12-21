#pragma once

#include "win/clip_export.hpp"
#include "win/clip_playback.hpp"
#include "win/clip_previews.hpp"
#include "win/preferences.hpp"
#include "win/ui_theme.hpp"

#include <functional>

namespace wsnip::win {

inline constexpr UINT clip_editor_done = WM_APP + 37;

class ClipEditor {
public:
    using PinFrame = std::function<void(Image)>;
    using Saved = std::function<void(const std::filesystem::path&)>;
    using Copied = std::function<HRESULT(const std::filesystem::path&)>;
    ClipEditor(HWND host, std::filesystem::path source, RecordingFormat format, const Preferences& prefs,
               std::filesystem::path staging, PinFrame pin_frame, Saved saved, Copied copied);
    ~ClipEditor();
    bool open();
    void adopt_source() { owns_source_ = true; }
    void focus() const;
    bool route(MSG& message);
    HWND window() const { return window_; }

private:
    enum Control {
        Undo, Redo, Split, Delete, Crop, Snapshot, Play, Mute, Reset, Save, CopyClip,
        Seek, Start, End, Status, SeekLabel, StartLabel, EndLabel,
        FormatLabel, OutputFormat, QualityLabel, GifQuality, SpeedLabel, Speed,
        CropFree, CropWide, CropStandard, CropSquare, CropReset, CropCancel, CropApply, StepBack, StepForward, Count
    };
    enum class Drag { None, Start, End, Playhead };
    enum class FrameOutput { Copy, Pin };
    static constexpr UINT snapshot_done = WM_APP + 39;
    struct EditPoint {
        ClipTimeline timeline;
        ClipExportOptions output;
        int64_t playhead;
        size_t selected;
    };
    struct CropGesture {
        Rect initial;
        Point anchor;
        Handle handle;
        bool drawing;
    };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(HWND, UINT, WPARAM, LPARAM);
    HWND make_control(Control id, const wchar_t* kind, const wchar_t* caption, DWORD style);
    bool controls();
    bool output_controls();
    void layout_output_controls(int top, int left);
    void sync_output_controls();
    void change_output(Control command);
    bool output_gif() const;
    bool apply_playback_speed();
    void layout();
    void paint();
    void paint_timeline(Painter& pen);
    void paint_frame();
    void resize_preview();
    LRESULT viewport_message(UINT, WPARAM, LPARAM);
    bool crop_keys(const MSG& message);
    void crop_action(Control command);
    void set_crop_accessibility(bool enabled);
    Rect crop_media_rect() const;
    void drag_crop(Point mouse);
    void set_crop_draft(Rect draft);
    void show_crop_controls();
    void update_crop_status();
    void previews_ready();
    void update();
    void change_range(Drag part, int64_t time);
    void move_drag(int x);
    EditPoint edit_point() const;
    void remember(EditPoint prior);
    void commit_gesture();
    void edit_segments(Control command);
    void seek(int64_t time, std::optional<size_t> segment = {});
    void step_playhead(bool forward, bool one_second);
    void send_pending_seek();
    void playback_failed();
    void play_pause();
    void pause();
    void tick();
    void save(bool clipboard = false);
    void snapshot_menu();
    void take_snapshot(FrameOutput action);
    void snapshot_complete(HRESULT result);
    int64_t preview_source_time() const;
    void close();
    void export_complete(HRESULT result);
    void show_save_error(HRESULT result);
    int64_t at_x(int x) const;
    int frame_x(int64_t time) const;
    int slider_position(int64_t time, int64_t duration) const;
    int64_t slider_time(HWND control) const;

    HWND host_{};
    HWND window_{};
    HWND viewport_{};
    HWND playback_viewport_{};
    std::array<HWND, Count> controls_{};
    HFONT font_{};
    HBRUSH background_{};
    int dpi_{96};
    std::filesystem::path source_;
    std::filesystem::path staging_;
    std::filesystem::path clipboard_output_;
    std::filesystem::path file_output_;
    RecordingFormat format_;
    const Preferences& prefs_;
    Palette palette_;
    UiTheme theme_;
    mutable UiControlPainter ui_painter_;
    PinFrame pin_frame_;
    Saved saved_;
    Copied copied_;
    Graphics graphics_;
    WindowSurface surface_;
    WindowSurface frame_surface_;
    std::array<ComPtr<ID2D1Bitmap>, clip_thumbnail_count> filmstrip_;
    ComPtr<ID2D1Bitmap> displayed_frame_;
    ClipPreviews previews_;
    ClipPreviewWorker preview_worker_;
    std::optional<ClipPlayback> playback_;
    std::jthread worker_;
    std::optional<FrameOutput> frame_action_;
    Image extracted_frame_;
    const wchar_t* feedback_{};
    ClipTimeline edit_timeline_;
    ClipExportOptions export_options_;
    std::optional<CropGesture> crop_gesture_;
    Rect crop_draft_;
    Point crop_aspect_;
    Rect timeline_;
    std::vector<EditPoint> undo_, redo_;
    std::optional<EditPoint> before_gesture_;
    Drag drag_{Drag::None};
    int drag_x_{};
    int64_t drag_value_{};
    int64_t drag_duration_{};
    size_t selected_{};
    size_t preview_segment_{};
    int64_t playhead_{};
    int64_t playback_start_{};
    std::optional<int64_t> pending_seek_;
    std::optional<int64_t> active_seek_;
    ULONGLONG playback_tick_{};
    bool owns_source_{};
    bool ready_{};
    bool can_play_{};
    bool playing_{};
    bool busy_{};
    bool close_after_work_{};
    bool closing_{};
    bool preview_error_{};
    bool cropping_{};
};

} // namespace wsnip::win
