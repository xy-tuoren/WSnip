#pragma once

#include "win/clip_export.hpp"
#include "win/clip_playback.hpp"
#include "win/clip_previews.hpp"
#include "win/preferences.hpp"

#include <functional>

namespace wsnip::win {

inline constexpr UINT clip_editor_done = WM_APP + 37;

class ClipEditor {
public:
    using PinFrame = std::function<void(Image)>;
    ClipEditor(HWND host, std::filesystem::path source, RecordingFormat format, const Preferences& prefs, PinFrame pin_frame);
    ~ClipEditor();
    bool open();
    void adopt_source() { owns_source_ = true; }
    void focus() const;
    bool route(MSG& message);
    HWND window() const { return window_; }

private:
    enum Control { Undo, Redo, Split, Delete, Snapshot, Play, Mute, Reset, Save, CopyClip, Seek, Start, End, Status, SeekLabel, StartLabel, EndLabel, Count };
    enum class Drag { None, Start, End, Playhead };
    enum class FrameOutput { Copy, Pin };
    static constexpr UINT snapshot_done = WM_APP + 39;
    struct EditPoint {
        ClipTimeline timeline;
        int64_t playhead;
        size_t selected;
    };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(HWND, UINT, WPARAM, LPARAM);
    bool controls();
    void layout();
    void paint();
    void paint_timeline(Painter& pen);
    void paint_frame();
    void previews_ready();
    void update();
    void change_range(Drag part, int64_t time);
    void move_drag(int x);
    EditPoint edit_point() const;
    void remember(EditPoint prior);
    void commit_gesture();
    void edit_segments(Control command);
    void seek(int64_t time, std::optional<size_t> segment = {});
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
    std::array<HWND, Count> controls_{};
    HFONT font_{};
    HBRUSH background_{};
    int dpi_{96};
    std::filesystem::path source_;
    std::filesystem::path clipboard_output_;
    RecordingFormat format_;
    const Preferences& prefs_;
    Palette palette_;
    PinFrame pin_frame_;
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
};

} // namespace wsnip::win
