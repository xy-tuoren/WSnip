#pragma once

#include "win/preferences.hpp"
#include "win/recording_worker.hpp"

namespace wsnip::win {

// The toolbar stays outside the capture rectangle, even when the driver uses
// GDI or the compositor declines capture exclusion.
Rect recording_controls_bounds(Rect region, Rect work, int dpi);

class RecordingSession {
public:
    RecordingSession(HWND host, Rect region, const Preferences& prefs);
    ~RecordingSession();
    bool open();
    bool route(MSG& msg);
    void invoke();
    HWND window() const { return panel_; }
    HRESULT status() const { return status_; }
    bool save(HWND owner) const;

private:
    enum class Stage { Configure, Countdown, Starting, Active, Paused, Encoding, Closing, Closed };
    enum Button { StartPause, Finish, Cancel, ButtonCount };

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool build_controls();
    void read_options();
    void refresh();
    void primary_action();
    void start();
    void finish();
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
    HFONT font_{};
    HBRUSH background_{};
    int dpi_{96};
    int display_rate_{60};
    Palette palette_;
    const Preferences& prefs_;
    Stage stage_{Stage::Configure};
    RecordingOptions options_;
    RecordingWorker worker_;
    std::filesystem::path temporary_;
    std::wstring displayed_status_;
    HRESULT status_{S_FALSE};
    ULONGLONG deadline_{};
    bool worker_started_{};
};

} // namespace wsnip::win
