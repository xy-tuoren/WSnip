#include "win/recording_session.hpp"

namespace wsnip::win {
namespace {
bool register_input(HWND target, USHORT usage) {
    RAWINPUTDEVICE device{0x01, usage, static_cast<DWORD>(target ? RIDEV_INPUTSINK : RIDEV_REMOVE), target};
    return RegisterRawInputDevices(&device, 1, sizeof(device)) != FALSE;
}

bool key_down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }
} // namespace

void RecordingSession::sync_input() {
    const bool active = stage_ == Stage::Active;
    const bool mouse = active && show_clicks_;
    const bool keyboard = active && show_keys_;
    if (mouse != mouse_input_ && register_input(mouse ? panel_ : nullptr, 0x02)) mouse_input_ = mouse;
    if (keyboard != keyboard_input_ && register_input(keyboard ? panel_ : nullptr, 0x06)) keyboard_input_ = keyboard;
    SendMessageW(hud_[0], BM_SETCHECK, show_clicks_ && (!active || mouse_input_) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(hud_[1], BM_SETCHECK, show_keys_ && (!active || keyboard_input_) ? BST_CHECKED : BST_UNCHECKED, 0);
}

void RecordingSession::raw_input(HRAWINPUT input) {
    if (stage_ != Stage::Active || (!show_clicks_ && !show_keys_)) return;
    RAWINPUT event{};
    UINT bytes = sizeof(event);
    if (GetRawInputData(input, RID_INPUT, &event, &bytes, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) return;
    if (event.header.dwType == RIM_TYPEMOUSE && mouse_input_ && show_clicks_) {
        constexpr auto down = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN;
        if (!(event.data.mouse.usButtonFlags & down)) return;
        const auto position = screen_cursor();
        if (!region_.contains(position)) return;
        const auto hit = WindowFromPoint({position.x, position.y});
        if (hit && GetAncestor(hit, GA_ROOTOWNER) == panel_) return;
        const auto time = worker_.elapsed();
        std::erase_if(clicks_, [time](const auto& click) { return time - click.time >= ripple_duration; });
        if (clicks_.size() == 12) clicks_.erase(clicks_.begin());
        clicks_.push_back({{position.x - region_.left, position.y - region_.top},
            (event.data.mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) == 0, time});
    } else if (event.header.dwType == RIM_TYPEKEYBOARD && keyboard_input_ && show_keys_) {
        const auto& key = event.data.keyboard;
        if ((key.Flags & RI_KEY_BREAK) || editing_text_ || !region_.contains(screen_cursor())) return;
        const auto foreground = GetForegroundWindow();
        RECT bounds{};
        if (!foreground || foreground == panel_ || !GetWindowRect(foreground, &bounds) || intersect(region_, rect(bounds)).empty()) return;
        auto label = recording_shortcut_label(key.VKey, key_down(VK_CONTROL), key_down(VK_LWIN) || key_down(VK_RWIN),
                                              key_down(VK_SHIFT), key_down(VK_MENU));
        if (label.empty()) return;
        badge_ = ShortcutBadge{std::move(label), worker_.elapsed()};
    } else return;
    publish_overlay();
}

void RecordingSession::publish_overlay() {
    const auto ink = ink_ ? ink_->ink() : nullptr;
    const auto draft = ink_ ? ink_->draft() : nullptr;
    if ((!ink || ink->empty()) && !draft && clicks_.empty() && !badge_) {
        worker_.set_overlay(nullptr);
    } else {
        const auto time = worker_.elapsed();
        std::erase_if(clicks_, [time](const auto& click) { return time - click.time >= ripple_duration; });
        if (badge_ && time - badge_->time >= badge_duration) badge_.reset();
        worker_.set_overlay(std::make_shared<const RecordingOverlay>(RecordingOverlay{ink, draft, clicks_, badge_}));
    }
}

void RecordingSession::arm_visual_timer() {
    if (!visual_timer_armed_ && stage_ == Stage::Active)
        visual_timer_armed_ = SetTimer(panel_, visual_timer, 25, nullptr) != 0;
}

void RecordingSession::tick_visuals() {
    if (stage_ != Stage::Active || !ink_) {
        KillTimer(panel_, visual_timer);
        visual_timer_armed_ = false;
        return;
    }
    const bool drawing = ink_->drawing();
    ink_->update_preview(worker_.elapsed());
    if (drawing && !ink_->drawing()) {
        if (editing_text_) end_text(false);
        drawing_failed_ = true;
        refresh();
    }
    if (!ink_->needs_ticks()) {
        KillTimer(panel_, visual_timer);
        visual_timer_armed_ = false;
    }
}

void RecordingSession::stop_visuals() {
    if (mouse_input_) register_input(nullptr, 0x02);
    if (keyboard_input_) register_input(nullptr, 0x06);
    mouse_input_ = keyboard_input_ = false;
    if (visual_timer_armed_) KillTimer(panel_, visual_timer);
    visual_timer_armed_ = false;
    if (ink_) ink_->shutdown();
}

} // namespace wsnip::win
