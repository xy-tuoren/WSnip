#pragma once

#include "win/capture_history.hpp"
#include "win/image_clipboard.hpp"
#include "win/image_text_scan.hpp"

#include <functional>
#include <thread>

namespace wsnip::win {

inline constexpr UINT history_preview_closed = WM_APP + 44;

class HistoryPreview {
public:
    using Recognize = std::function<bool(std::shared_ptr<const Image>, Point, bool)>;

    HistoryPreview(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
                   Recognize recognize);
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
    Rect placement() const;
    std::optional<size_t> text_hit(Point point, bool nearest = false) const;
    void start_text_scan(bool select_all);
    void finish_text_scan(WPARAM ticket);
    void clear_text();
    void text_changed(bool announce);
    void focus_text();

    HWND host_;
    CaptureHistory& history_;
    CaptureClipboard& clipboard_;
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
    std::shared_ptr<const Image> decoded_;
    std::shared_ptr<const Image> preview_;
    std::shared_ptr<ImageTextScan> text_scan_;
    ImageText text_;
    ImageTextAccessibility text_accessibility_;
    OcrLanguage text_language_{};
    bool text_attempted_{};
    bool text_select_all_{};
    bool text_dragging_{};
    const wchar_t* status_message_{};
    bool ocr_alternate_{};
    bool closing_{};
};

} // namespace wsnip::win
