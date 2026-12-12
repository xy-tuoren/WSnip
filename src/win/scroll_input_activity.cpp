#include "win/scroll_input_activity.hpp"

namespace wsnip::win {
void ScrollInputActivity::start(HWND target, HWND source) {
    reset();
    source_ = source;
    if (!source) return;
    RAWINPUTDEVICE devices[]{{1, 2, RIDEV_INPUTSINK, target}, {1, 6, RIDEV_INPUTSINK, target}};
    registered_ = RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE)) != FALSE;
}

void ScrollInputActivity::stop() {
    if (registered_) {
        RAWINPUTDEVICE devices[]{{1, 2, RIDEV_REMOVE, nullptr}, {1, 6, RIDEV_REMOVE, nullptr}};
        RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE));
    }
    registered_ = false;
    automatic(false);
    reset();
}

bool ScrollInputActivity::observe(HRAWINPUT input) {
    if (!registered_) return false;
    RAWINPUT event{};
    UINT size = sizeof(event);
    if (GetRawInputData(input, RID_INPUT, &event, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return false;
    HWND target{};
    if (event.header.dwType == RIM_TYPEKEYBOARD) {
        if (event.data.keyboard.Flags & RI_KEY_BREAK) return false;
        target = GetForegroundWindow(); // Only note an interaction time. The key itself is never needed.
    } else if (event.header.dwType == RIM_TYPEMOUSE) {
        const auto& mouse = event.data.mouse;
        constexpr int gestures = RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL | RI_MOUSE_LEFT_BUTTON_DOWN |
                                 RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN;
        if (!(mouse.usButtonFlags & gestures)) {
            if ((!mouse.lLastX && !mouse.lLastY) || !((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_MBUTTON) |
                                                       GetAsyncKeyState(VK_RBUTTON)) & 0x8000)) return false;
        }
        POINT point{};
        if (!GetCursorPos(&point)) return false;
        target = WindowFromPoint(point);
    } else return false;
    if (source_ && GetAncestor(target, GA_ROOT) != source_ && GetAncestor(target, GA_ROOTOWNER) != source_) return false;
    const auto now = GetTickCount64();
    const auto age = static_cast<LONG>(static_cast<DWORD>(now) - static_cast<DWORD>(GetMessageTime()));
    if (age > 1000 || age < -32) return false;
    const auto time = age > 0 ? now - static_cast<DWORD>(age) : now;
    if (event.header.dwType == RIM_TYPEMOUSE && (event.data.mouse.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL)))
        note_wheel(time);
    else last_.store(time);
    return true;
}

bool ScrollInputActivity::active() const {
    if (!registered_ || automatic_.load()) return true;
    const auto last = last_.load();
    return last && GetTickCount64() - last <= 1000;
}
} // namespace wsnip::win
