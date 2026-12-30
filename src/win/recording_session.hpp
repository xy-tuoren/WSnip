#pragma once

#include "win/preferences.hpp"
#include "win/recording_ink.hpp"
#include "win/recording_worker.hpp"
#include "win/ui_theme.hpp"

#include <functional>

namespace wsnip::win {

Rect recording_controls_bounds(Rect region, Rect work, int dpi);

class RecordingSession {
public:
    enum class Output { Save, SaveAs, Edit, Copy };
    RecordingSession(HWND host, Rect region, const Preferences& prefs, std::filesystem::path staging,
                     std::function<bool(RecordingFormat)> remember_format);
    ~RecordingSession();
    bool open();
    bool route(MSG& msg);
    void invoke();
    void focus_controls();
    HWND window() const { return panel_; }
    HRESULT status() const { return status_; }
    Output output() const { return output_; }
    const std::filesystem::path& temporary() const { return temporary_; }
    RecordingFormat format() const { return options_.format; }
    void release_file() { temporary_.clear(); }
    bool quick_save(std::filesystem::path& saved) const;
    bool save_as(HWND owner, std::filesystem::path& saved) const;

private:
    enum class Stage { Configure, Adjust, Countdown, Starting, Active, Paused, Encoding, Closing, Closed };
    enum Button { Draw, StartPause, Trim, Copy, Finish, Cancel, AdjustArea, ButtonCount };
    enum DrawingId { ToolFirst = 520, StyleColor = 528, StyleWidth, Laser, UndoInk, RedoInk, ClearInk,
                     InkText, ApplyText, DiscardText, ClickHud, KeyHud };
    static constexpr UINT_PTR update_timer = 1, visual_timer = 2;

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool build_controls();
    bool position_panel(Rect area);
    void layout_controls();
    bool is_recording() const { return stage_ == Stage::Active || stage_ == Stage::Paused; }
    static LRESULT CALLBACK track_action(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void install_tips();
    const wchar_t* tooltip(HWND control) const;
    void paint_recording_status(const DRAWITEMSTRUCT& item) const;
    void paint_recording_action(HWND control, HDC dc, RECT area, bool pressed, bool focused) const;
    bool build_drawing_controls();
    void refresh_drawing_controls();
    void set_drawing_accessibility(bool enabled);
    void ink_changed();
    void toggle_drawing();
    bool drawing_command(WPARAM wp);
    bool route_drawing(MSG& msg);
    void begin_text();
    void end_text(bool commit);
    void sync_input();
    void raw_input(HRAWINPUT input);
    void publish_overlay();
    void arm_visual_timer();
    void tick_visuals();
    void stop_visuals();
    void load_format_choices();
    void read_options();
    void format_changed(WORD notice);
    bool configuring() const { return stage_ == Stage::Configure || stage_ == Stage::Adjust; }
    bool protect_controls();
    void toggle_adjustment();
    void remove_adjust_window();
    bool layout_region(Rect next, bool reshape);
    bool adjust_keys(MSG& msg);
    LRESULT adjust_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void paint_frame(HDC dc, const RECT& dirty) const;
    void refresh();
    void primary_action();
    void start();
    void finish(Output output = Output::Save);
    void cancel();
    void close(HRESULT result);
    void tick();
    void set_sleep_inhibited(bool inhibit);
    bool disk_space_low() const;
    void paint_panel_bg(HDC dc) const;
    void paint_button(const DRAWITEMSTRUCT& item) const;

    HWND host_;
    Rect region_;
    HWND panel_{};
    HWND frame_{};
    HWND adjust_window_{}, adjust_hint_{};
    Rect source_monitor_{}, source_work_{}, drag_region_{};
    Point drag_origin_{};
    Handle drag_grip_{Handle::None};
    HWND status_label_{}, tips_{}, hovered_{};
    std::array<HWND, 4> labels_{};
    std::array<HWND, 4> combos_{};
    std::array<HWND, ButtonCount> buttons_{};
    std::array<HWND, recording_tools.size()> tools_{};
    std::array<HWND, 6> styles_{};
    std::array<HWND, 3> text_controls_{};
    std::array<HWND, 2> hud_{};
    HFONT font_{};
    HBRUSH background_{};
    int dpi_{96};
    int display_rate_{60};
    Palette palette_;
    UiTheme theme_;
    Graphics graphics_;
    mutable UiControlPainter bar_painter_;
    mutable UiControlPainter ui_painter_;
    const Preferences& prefs_;
    std::function<bool(RecordingFormat)> remember_format_;
    RecordingFormat committed_format_;
    RecordingFrameRate mp4_rate_{RecordingFrameRate::Fps30};
    RecordingAudio mp4_audio_{RecordingAudio::None};
    bool format_list_open_{}, format_save_failed_{}, controls_need_space_{};
    Stage stage_{Stage::Configure};
    RecordingOptions options_;
    RecordingWorker worker_;
    std::optional<RecordingInkCanvas> ink_;
    std::vector<ClickRipple> clicks_;
    std::optional<ShortcutBadge> badge_;
    HWND previous_focus_{};
    bool mouse_input_{};
    bool keyboard_input_{};
    bool show_clicks_{true};
    bool show_keys_{};
    bool editing_text_{};
    bool visual_timer_armed_{};
    bool drawing_failed_{};
    std::filesystem::path staging_;
    std::filesystem::path temporary_;
    std::wstring displayed_status_, clock_text_, source_text_, tip_text_;
    RecordingAudio audio_alert_{RecordingAudio::None};
    HRESULT status_{S_FALSE};
    ULONGLONG deadline_{};
    ULONGLONG last_disk_check_{};
    bool sleep_inhibited_{};
    bool low_disk_stop_{};
    bool gif_cap_reached_{};
    bool worker_started_{};
    Output output_{Output::Save};
};

} // namespace wsnip::win
