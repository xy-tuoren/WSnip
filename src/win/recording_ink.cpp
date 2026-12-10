#include "win/recording_ink.hpp"
#include "win/selection_view.hpp"

#include <windowsx.h>
#include <cstdlib>
#include <utility>

namespace wsnip::win {
namespace {
constexpr auto class_name = L"WSnip.RecordingInk";
constexpr size_t max_stroke_points = 4096;

Point constrained(Tool tool, Point start, Point end, Rect bounds, bool shift) {
    if (!shift) return end;
    const int dx = end.x - start.x, dy = end.y - start.y;
    if (tool == Tool::Highlight) return {end.x, start.y};
    if (tool == Tool::Arrow || tool == Tool::Number) {
        const int x = std::abs(dx), y = std::abs(dy);
        if (x > y * 2) return {end.x, start.y};
        if (y > x * 2) return {start.x, end.y};
    } else if (tool != Tool::Rectangle && tool != Tool::Ellipse && tool != Tool::Spotlight) return end;
    const int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    const int side = std::min({std::max(std::abs(dx), std::abs(dy)),
        sx < 0 ? start.x : bounds.right - 1 - start.x, sy < 0 ? start.y : bounds.bottom - 1 - start.y});
    return {start.x + sx * side, start.y + sy * side};
}
} // namespace

RecordingInkCanvas::~RecordingInkCanvas() { shutdown(); }

bool RecordingInkCanvas::open() {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = dispatch;
    cls.lpszClassName = class_name;
    if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    constexpr DWORD style = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    window_ = CreateWindowExW(style, class_name, L"", WS_POPUP, region_.left, region_.top,
        region_.width(), region_.height(), nullptr, nullptr, cls.hInstance, this);
    // Set affinity on the hidden window before enabling per-pixel layering.
    // Some DWM versions reject an affinity change once the window is layered.
    DWORD affinity{};
    if (window_ && SetWindowDisplayAffinity(window_, WDA_EXCLUDEFROMCAPTURE) &&
        SetWindowLongPtrW(window_, GWL_EXSTYLE, style | WS_EX_LAYERED) &&
        GetWindowDisplayAffinity(window_, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE) return true;
    shutdown();
    return false;
}

bool RecordingInkCanvas::set_drawing(bool active) {
    if (active == drawing_) return true;
    if (active && !window_ && !open()) return false;
    if (!active) cancel_draft();
    drawing_ = active;
    if (window_) {
        const auto style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        SetWindowLongPtrW(window_, GWL_EXSTYLE, active ? style & ~WS_EX_TRANSPARENT : style | WS_EX_TRANSPARENT);
    }
    dirty_ = true;
    if (repaint(now())) return true;
    shutdown();
    return false;
}

void RecordingInkCanvas::shutdown() {
    drawing_ = false;
    draft_.reset();
    published_draft_.reset();
    dirty_ = false;
    if (const auto window = std::exchange(window_, nullptr)) DestroyWindow(window);
    preview_.reset();
}

bool RecordingInkCanvas::repaint(int64_t time) {
    if (!window_) { dirty_ = false; return true; }
    const RecordingOverlay overlay{ink_, published_draft_, {}, {}};
    if (!dirty_ && !overlay.evolves(preview_time_, time)) return true;
    if (!drawing_ && !overlay.visible(time)) {
        ShowWindow(window_, SW_HIDE);
        preview_.reset();
    } else {
        if (!preview_) preview_.emplace();
        const Point size{region_.width(), region_.height()};
        if (!preview_->render(overlay, size, size, dpi_, time, drawing_) || !preview_->present(window_, region_)) return false;
        if (!IsWindowVisible(window_)) {
            constexpr auto flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW;
            if (!SetWindowPos(window_, controls_, 0, 0, 0, 0, flags)) return false;
        }
    }
    preview_time_ = time;
    dirty_ = false;
    return true;
}

bool RecordingInkCanvas::needs_ticks() const {
    return dirty_ || std::ranges::any_of(history_.marks(), [](const auto& item) { return item.fades_from.has_value(); });
}

void RecordingInkCanvas::update_preview(int64_t time) {
    if (std::ranges::any_of(history_.marks(), [time](const auto& item) { return item.opacity(time) <= 0; }) &&
        history_.expire(time)) publish(true);
    else if (dirty_ && draft_ && !text_pending()) publish();
    if (!repaint(time)) {
        cancel_draft();
        shutdown();
        dirty_ = false;
        if (on_change) on_change();
    }
}

void RecordingInkCanvas::publish(bool changed_history) {
    if (changed_history) ink_ = std::make_shared<const InkMarks>(history_.marks());
    published_draft_ = draft_ ? std::make_shared<const Mark>(*draft_) : nullptr;
    dirty_ = true;
    if (on_change) on_change();
}

void RecordingInkCanvas::begin(Point position) {
    if (draft_) finish();
    Mark mark;
    mark.tool = tool_;
    mark.from = mark.to = position;
    mark.color = color;
    mark.size = width * dpi_ / 96.0f;
    if (tool_ == Tool::Pen || tool_ == Tool::Highlight) {
        if (tool_ == Tool::Highlight) mark.size *= 3.5f;
        mark.path.push_back(position);
        mark.path.reserve(128);
    }
    if (tool_ == Tool::Number) {
        mark.size = (10 + width / 2) * dpi_ / 96.0f;
        mark.number = history_.next_number();
    }
    if (tool_ == Tool::Text) {
        mark.capsule = true;
        mark.size = (12 + width * 1.5f) * dpi_ / 96.0f;
    }
    draft_ = std::move(mark);
    publish();
    if (text_pending()) { if (on_text) on_text(); }
    else SetCapture(window_);
}

void RecordingInkCanvas::extend(Point position, bool shift) {
    if (!draft_ || text_pending()) return;
    const Rect bounds{0, 0, region_.width(), region_.height()};
    position = {std::clamp(position.x, 0, bounds.right - 1), std::clamp(position.y, 0, bounds.bottom - 1)};
    position = constrained(tool_, draft_->from, position, bounds, shift);
    if (position == draft_->to) return;
    draft_->to = position;
    if (!draft_->path.empty()) {
        if (shift && tool_ == Tool::Highlight) draft_->path = {draft_->from, position};
        else if (draft_->path.size() < max_stroke_points) draft_->path.push_back(position);
        else draft_->path.back() = position;
    }
    // Collapse bursts of drag messages into a single snapshot per paint tick.
    if (!dirty_) {
        dirty_ = true;
        if (on_drag) on_drag();
    }
}

void RecordingInkCanvas::finish() {
    if (!draft_) return;
    auto mark = std::move(*draft_);
    draft_.reset();
    if (window_ && GetCapture() == window_) ReleaseCapture();
    const auto time = now();
    history_.expire(time);
    history_.push(std::move(mark), laser ? std::optional(time) : std::nullopt);
    publish(true);
}

void RecordingInkCanvas::cancel_draft() {
    if (!draft_) return;
    draft_.reset();
    if (window_ && GetCapture() == window_) ReleaseCapture();
    publish();
}

void RecordingInkCanvas::set_tool(Tool tool) {
    if (tool != tool_) { finish(); tool_ = tool; }
}

void RecordingInkCanvas::set_text(std::wstring text) {
    if (!text_pending()) return;
    draft_->text = std::move(text);
    // Let the editor remain private until its text is applied to the clip.
}

void RecordingInkCanvas::finish_text(bool commit) {
    if (text_pending()) { if (commit) finish(); else cancel_draft(); }
}

void RecordingInkCanvas::undo() { cancel_draft(); history_.expire(now()); history_.undo(); publish(true); }
void RecordingInkCanvas::redo() { cancel_draft(); history_.expire(now()); history_.redo(); publish(true); }
void RecordingInkCanvas::clear() { cancel_draft(); history_.expire(now()); history_.clear(); publish(true); }

LRESULT CALLBACK RecordingInkCanvas::dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<RecordingInkCanvas*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    auto* self = reinterpret_cast<RecordingInkCanvas*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg != WM_NCDESTROY) {
        try { return self->message(hwnd, msg, wp, lp); }
        catch (...) { return msg == WM_NCCREATE ? FALSE : 0; }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT RecordingInkCanvas::message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const Point position{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_NCHITTEST: if (!drawing_) return HTTRANSPARENT; break;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETCURSOR:
        if (drawing_) { SetCursor(LoadCursorW(nullptr, tool_ == Tool::Text ? IDC_IBEAM : IDC_CROSS)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: if (drawing_) begin(position); return 0;
    case WM_MOUSEMOVE:
        if (drawing_ && (wp & MK_LBUTTON) && GetCapture() == hwnd) extend(position, (wp & MK_SHIFT) != 0);
        return 0;
    case WM_LBUTTONUP:
        if (drawing_ && GetCapture() == hwnd) { extend(position, (wp & MK_SHIFT) != 0); finish(); }
        return 0;
    case WM_CAPTURECHANGED: if (!text_pending()) finish(); return 0;
    case WM_RBUTTONDOWN: if (drawing_) undo(); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace wsnip::win
