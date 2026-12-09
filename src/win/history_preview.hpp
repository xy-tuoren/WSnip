#pragma once

#include "win/capture_history.hpp"
#include "win/preferences.hpp"

#include <functional>
#include <thread>

namespace wsnip::win {

inline constexpr UINT history_preview_closed = WM_APP + 44;

class HistoryPreview {
public:
    using Recognize = std::function<bool(Image, Point, bool)>;

    HistoryPreview(HWND host, CaptureHistory& history, const Preferences& prefs, Recognize recognize);
    ~HistoryPreview();
    bool present(std::vector<CaptureEntry> entries, size_t index);
    bool route(MSG& message);
    HWND window() const { return window_; }
    bool closing() const { return closing_; }

private:
    enum class Job { Idle, Preview, Copy, Ocr };
    enum Button { Previous, Next, Copy, Ocr, Close, Count };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT, WPARAM, LPARAM);
    void layout();
    void fonts();
    void paint();
    void select(size_t index);
    void step(int direction);
    void request(Job job);
    void start_pending();
    void settle();
    void update();
    void close();

    HWND host_;
    CaptureHistory& history_;
    const Preferences& prefs_;
    Recognize recognize_;
    HWND window_{};
    HWND status_{};
    std::array<HWND, Count> buttons_{};
    HFONT font_{};
    int dpi_{96};
    Rect viewport_;
    Graphics graphics_;
    WindowSurface surface_;
    std::vector<CaptureEntry> entries_;
    size_t index_{};
    std::jthread worker_;
    uint64_t request_id_{};
    uint64_t running_id_{};
    Job pending_{Job::Idle};
    Job running_{Job::Idle};
    Image decoded_;
    Image preview_;
    const wchar_t* status_message_{};
    bool ocr_alternate_{};
    bool closing_{};
};

} // namespace wsnip::win
