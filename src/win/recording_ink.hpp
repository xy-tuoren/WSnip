#pragma once

#include "win/recording_compositor.hpp"

#include <functional>

namespace wsnip::win {

inline constexpr std::array recording_tools{Tool::Pen, Tool::Highlight, Tool::Arrow, Tool::Rectangle,
    Tool::Ellipse, Tool::Number, Tool::Text, Tool::Spotlight};

class RecordingInkCanvas {
public:
    RecordingInkCanvas(Rect region, int dpi, HWND controls) : region_(region), dpi_(dpi), controls_(controls) {}
    ~RecordingInkCanvas();
    bool set_drawing(bool active);
    void shutdown();
    void update_preview(int64_t time);
    void set_tool(Tool tool);
    void set_text(std::wstring text);
    void finish_text(bool commit);
    void undo();
    void redo();
    void clear();
    HWND window() const { return window_; }
    bool drawing() const { return drawing_; }
    bool needs_ticks() const;
    bool text_pending() const { return draft_ && draft_->tool == Tool::Text; }
    Tool tool() const { return tool_; }
    bool can_undo() const { return history_.can_undo(); }
    bool can_redo() const { return history_.can_redo(); }
    bool has_ink() const { return !history_.marks().empty(); }
    std::shared_ptr<const InkMarks> ink() const { return ink_; }
    std::shared_ptr<const Mark> draft() const { return published_draft_; }

    float width{4.0f};
    uint32_t color{0xfffa414a};
    bool laser{};
    std::function<int64_t()> elapsed;
    std::function<void()> on_change;
    std::function<void()> on_drag;
    std::function<void()> on_text;

private:
    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool open();
    void begin(Point position);
    void extend(Point position, bool shift);
    void finish();
    void cancel_draft();
    void publish(bool changed_history = false);
    bool repaint(int64_t time);
    int64_t now() const { return elapsed ? elapsed() : 0; }

    Rect region_;
    int dpi_;
    HWND controls_;
    HWND window_{};
    std::optional<RecordingCompositor> preview_;
    RecordingInkHistory history_;
    std::shared_ptr<const InkMarks> ink_;
    std::optional<Mark> draft_;
    std::shared_ptr<const Mark> published_draft_;
    Tool tool_{Tool::Pen};
    int64_t preview_time_{};
    bool drawing_{};
    bool dirty_{};
};

} // namespace wsnip::win
