#include "win/pin.hpp"
#include "win/image_clipboard.hpp"
#include "win/shelf_items.hpp"

#include <utility>

namespace wsnip::win {
namespace {
constexpr DWORD hover_ms = 280;

uint32_t tint_pixel(uint32_t pixel, uint32_t shade) {
    // Match the layered window's premultiplied BGRA without altering its alpha
    // or turning transparent image margins into hit targets.
    const auto coverage = pixel >> 24;
    const auto weight = shade >> 24;
    uint32_t tinted = pixel & 0xff000000u;
    for (const auto channel : {0, 8, 16}) {
        const auto base = (pixel >> channel) & 255u;
        const auto color = (((shade >> channel) & 255u) * coverage + 127) / 255u;
        tinted |= ((base * (255u - weight) + color * weight + 127) / 255u) << channel;
    }
    return tinted;
}
} // namespace

void Pin::track_text_hover() {
    if (passthrough_ || text_hover_tracking_ || text_job_ ||
        (text_scan_attempted_ && text_language_ == prefs_.ocr_language)) return;
    TRACKMOUSEEVENT tracking{sizeof(tracking), TME_HOVER | TME_LEAVE, hwnd_, hover_ms};
    text_hover_tracking_ = TrackMouseEvent(&tracking) != FALSE;
}

void Pin::start_text_scan(bool select_all) {
    if (passthrough_ || !IsWindowVisible(hwnd_)) return;
    if (text_language_ != prefs_.ocr_language) reset_text();
    text_language_ = prefs_.ocr_language;
    if (select_all && text_.size()) {
        focus_text();
        text_.select(0, text_.size() - 1);
        text_changed(true);
        return;
    }
    if (select_all) focus_text();
    if (text_job_) {
        text_select_all_ = text_select_all_ || select_all;
        return;
    }
    if (!select_all && text_scan_attempted_) return;
    text_job_ = ImageTextScan::start(hwnd_, text_ready, image_, text_language_);
    if (!text_job_) {
        if (select_all) MessageBeep(MB_ICONWARNING);
        return;
    }
    text_select_all_ = select_all;
}

void Pin::finish_text_scan(WPARAM ticket) {
    if (!text_job_ || !text_job_->take(ticket, text_)) return;
    text_job_.reset();
    text_scan_attempted_ = true;
    if (std::exchange(text_select_all_, false)) {
        if (text_.size()) {
            text_.select(0, text_.size() - 1);
            text_changed(true);
        } else if (GetForegroundWindow() == hwnd_) {
            notify_failure(L"这张贴图里没有找到可选择的文字。", L"No selectable text was found on this pin.");
        }
    }
    const auto pointer = screen_cursor();
    if (WindowFromPoint({pointer.x, pointer.y}) == hwnd_) SendMessageW(hwnd_, WM_SETCURSOR, reinterpret_cast<WPARAM>(hwnd_), HTCLIENT);
}

void Pin::cancel_text_scan() {
    if (text_job_) text_job_->cancel();
    text_job_.reset();
    text_select_all_ = false;
}

void Pin::reset_text() {
    cancel_text_scan();
    last_blank_click_ = {};
    if (hwnd_) {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_CANCEL | TME_HOVER | TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tracking);
    }
    text_accessibility_.clear(hwnd_);
    text_ = {};
    text_hover_tracking_ = false;
    text_scan_attempted_ = false;
    if (drag_ == Drag::Text) {
        drag_ = Drag::None;
        if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    }
}

void Pin::focus_text() {
    text_accessibility_.attach(hwnd_, prefs_.label(L"贴图文字", L"Text on pin"),
        prefs_.label(L"左右方向键选词。按住 Shift 扩选。Ctrl+A 全选，Ctrl+C 复制所选文字。",
                     L"Use Left or Right to select a word. Hold Shift to extend. Ctrl+A selects all, Ctrl+C copies text."));
    if (GetForegroundWindow() != hwnd_) SetForegroundWindow(hwnd_);
    if (GetForegroundWindow() == hwnd_) SetFocus(hwnd_);
}

void Pin::text_changed(bool announce) {
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (announce) text_accessibility_.announce(hwnd_, text_.text());
}

void Pin::clear_text_selection() {
    text_select_all_ = false;
    if (text_.clear()) text_changed(true);
}

std::optional<size_t> Pin::text_hit(Point client, bool nearest) const {
    if (!text_.size() || text_language_ != prefs_.ocr_language) return {};
    RECT bounds{};
    GetClientRect(hwnd_, &bounds);
    const auto placement = rect(bounds);
    if (!nearest && !placement.contains(client)) return {};
    return text_.hit(image_text_pixel(client, placement, {image_->width(), image_->height()}), nearest);
}

bool Pin::near_text(Point client, int margin) const {
    RECT bounds{};
    GetClientRect(hwnd_, &bounds);
    const Point image_size{image_->width(), image_->height()};
    const auto placement = rect(bounds);
    return std::ranges::any_of(text_.words(), [&](const auto& word) {
        return image_text_placement(word.bounds, image_size, placement).inflated(margin).contains(client);
    });
}

bool Pin::handle_text_key(WPARAM key) {
    const bool control = GetKeyState(VK_CONTROL) < 0;
    if (control && key == 'A') {
        start_text_scan(true);
        return true;
    }
    if (control && key == 'C') {
        if (text_.caret()) copy_selected_text();
        else invoke(Copy);
        return true;
    }
    if (key == VK_ESCAPE && (text_.caret() || text_select_all_)) {
        clear_text_selection();
        return true;
    }
    if (!text_.size() || ((key == VK_LEFT || key == VK_RIGHT) && !text_.caret()) ||
        (key != VK_LEFT && key != VK_RIGHT && key != VK_HOME && key != VK_END)) return false;
    const auto last = text_.size() - 1;
    const auto caret = text_.caret();
    size_t next = 0;
    if (key == VK_END) next = last;
    else if (key == VK_LEFT) next = caret ? *caret - (*caret > 0) : last;
    else if (key == VK_RIGHT && caret) next = std::min(last, *caret + 1);
    if (GetKeyState(VK_SHIFT) < 0 && caret) text_.extend(next);
    else text_.select(next, next);
    text_changed(true);
    return true;
}

bool Pin::copy_selected_text() {
    const auto selection = text_.text();
    if (selection.empty()) return false;
    if (copy_text(hwnd_, selection)) return true;
    notify_failure(L"复制文字失败。", L"Couldn't copy the text.");
    return false;
}

void Pin::paint_text(ID2D1RenderTarget& target, Rect content) {
    const auto selected = text_.selected();
    if (selected.empty()) return;
    Painter painter(target, graphics_);
    paint_image_text(painter, text_, {image_->width(), image_->height()}, content);
}

void Pin::paint_text(BgraDib& layer, int stride, Rect content) {
    const auto selected = text_.selected();
    if (selected.empty()) return;
    const auto shade = image_text_highlight();
    const Point image_size{image_->width(), image_->height()};
    for (const auto& word : selected) {
        const auto box = image_text_placement(word.bounds, image_size, content);
        for (int y = box.top; y < box.bottom; ++y) {
            auto* row = layer.pixels() + static_cast<size_t>(y) * stride;
            for (int x = box.left; x < box.right; ++x) row[x] = tint_pixel(row[x], shade);
        }
    }
}

} // namespace wsnip::win
