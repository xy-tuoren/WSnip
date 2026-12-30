#pragma once

#include "core/scroll_auto_pilot.hpp"
#include "win/long_shot_layout.hpp"
#include "win/overlay.hpp"
#include "win/scroll_sampler.hpp"

namespace wsnip::win {

class LongShot {
public:
    LongShot(HWND host, Rect region, const Preferences& prefs);
    ~LongShot();
    bool open();
    bool route(MSG& msg);
    void focus_controls();
    void pin_current() { act(Action::Pin); }
    HWND window() const { return controls_.hwnd; }
    std::optional<SelectionResult> take_result() { return std::move(result_); }
    bool capture_failed() const { return capture_failed_; }
    int viewport_position() const { return viewport_position_; }
    bool sampled_after(ULONGLONG time) { return sampler_.sampled_after(time); }
    bool waiting_for_input() const { return sampler_.waiting_for_input(); }

private:
    enum class Action { Auto, Axis, Undo, Annotate, Ocr, Translate, Pin, Save, Cancel, Copy };
    static_assert(static_cast<int>(Action::Copy) + 1 == scroll_button_count);
    static constexpr int button_base = 400;
    enum class Part { Frame, Preview, Controls };
    struct Panel { LongShot* owner; Part kind; HWND hwnd{}; };

    static LRESULT CALLBACK watch_wheel(int code, WPARAM event, LPARAM data);
    static thread_local LongShot* wheel_owner_;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(Panel& panel, UINT msg, WPARAM wp, LPARAM lp);
    bool create_panel(Panel& panel, Rect bounds, const wchar_t* title);
    bool start_wheel_watch();
    void stop_wheel_watch();
    void paint(Panel& panel);
    static LRESULT CALLBACK track_button(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void install_tips();
    const wchar_t* tooltip(HWND child) const;
    void shape_controls();
    void paint_bar(HDC dc);
    void paint_status(const DRAWITEMSTRUCT& item);
    void paint_button(const DRAWITEMSTRUCT& item);
    bool shape_frame(Rect badge);
    void prepare_hint();
    void sync_hint();
    void paint_hint(HDC dc);
    void paint_pause_edge(Painter& pen, Rect image);
    const wchar_t* pause_direction() const;
    void update_labels();
    void sample_update();
    void act(Action action);
    void finish(std::optional<Output> output);
    void close();
    void auto_scroll();
    void park_auto_cursor();
    void advance_auto_cursor(int probe);
    void restore_auto_cursor();
    void observe_auto(std::optional<ScrollEdge> growth = {});
    void take_over(uint64_t now);
    void stop_auto();
    void start_auto();
    void hide_panels();
    Point preview_budget() const;
    const wchar_t* caption(Action action) const;
    std::wstring status() const;

    HWND host_{};
    Rect region_;
    Rect work_;
    const Preferences& prefs_;
    int dpi_{96};
    Panel frame_{this, Part::Frame};
    Panel preview_panel_{this, Part::Preview};
    Panel controls_{this, Part::Controls};
    std::array<HWND, scroll_button_count> buttons_{};
    HWND status_{};
    HWND tips_{}, hovered_{};
    Rect status_box_{};
    std::wstring displayed_status_, tip_text_;
    HFONT font_{};
    Palette palette_;
    UiTheme theme_{};
    UiControlPainter ui_painter_;
    Graphics graphics_;
    WindowSurface preview_surface_;
    ScrollPreview preview_;
    LongShotLayout layout_;
    ScrollSampler sampler_;
    ScrollAxis axis_{ScrollAxis::Vertical};
    ScrollStep step_{ScrollStep::Unchanged};
    HWND source_window_{};
    struct ParkedCursor {
        Point original, landing;
        AutoScrollTargets targets;
        int probe{};
    };
    std::optional<ParkedCursor> parked_cursor_;
    HHOOK wheel_hook_{};
    bool manual_takeover_{};
    std::optional<ScrollAutoPilot> auto_pilot_;
    AutoScrollEnd auto_end_{};
    ULONGLONG auto_time_{}, last_tick_{}, last_auto_wheel_{};
    ScrollDirection direction_;
    ScrollEdge target_edge_{ScrollEdge::End};
    int viewport_length_{};
    int viewport_position_{};
    int content_length_{};
    std::optional<ScrollEdge> reached_edge_;
    Rect hint_layout_, visible_hint_;
    bool manual_guide_{}, recently_aligned_{};
    bool auto_waiting_{};
    bool hotkey_registered_{};
    bool can_undo_{};
    bool capture_failed_{};
    bool ended_{};
    bool ocr_alternate_{};
    std::optional<Output> exporting_;
    std::optional<SelectionResult> result_;
};

} // namespace wsnip::win
