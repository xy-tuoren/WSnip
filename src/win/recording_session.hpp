#pragma once

#include "win/preferences.hpp"
#include "win/recording_ink.hpp"
#include "win/recording_worker.hpp"

#include <functional>

namespace wsnip::win {

Rect recording_controls_bounds(Rect region, Rect work, int dpi);

class RecordingSession {
public:
    enum class Output { Save, Edit, Copy };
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
    bool save(HWND owner, std::filesystem::path& saved) const;

private:
    enum class Stage { Configure, Countdown, Starting, Active, Paused, Encoding, Closing, Closed };
    enum Button { Draw, StartPause, Trim, Copy, Finish, Cancel, ButtonCount };
    enum DrawingId { ToolFirst = 520, StyleColor = 528, StyleWidth, Laser, UndoInk, RedoInk, ClearInk,
                     InkText, ApplyText, DiscardText, ClickHud, KeyHud };
    static constexpr UINT_PTR visual_timer = 2;

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool build_controls();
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
    void read_options();
    void format_changed(WORD notice);
    void refresh();
    void primary_action();
    void start();
    void finish(Output output = Output::Save);
    void cancel();
    void close(HRESULT result);
    void tick();
    void paint_button(const DRAWITEMSTRUCT& item) const;

    HWND host_;
    Rect region_;
    HWND panel_{};
    HWND frame_{};
    HWND status_label_{};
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
    const Preferences& prefs_;
    std::function<bool(RecordingFormat)> remember_format_;
    RecordingFormat committed_format_;
    bool format_list_open_{}, format_save_failed_{};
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
    std::wstring displayed_status_;
    HRESULT status_{S_FALSE};
    ULONGLONG deadline_{};
    bool worker_started_{};
    Output output_{Output::Save};
};

} // namespace wsnip::win
