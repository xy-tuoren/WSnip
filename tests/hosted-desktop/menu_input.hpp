#pragma once

#include "environment.hpp"

#include <cstdio>

namespace desktop_test {
// The shell creates the popup before its menu loop can consume navigation.
// Observe the live highlight before sending Enter, including on a slow guest.
inline bool menu_key(HWND owner, HWND popup, WORD key) {
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    const auto thread = GetWindowThreadProcessId(owner, nullptr);
    BOOL active{};
    if (!hosted() || !thread || !IsWindowVisible(popup) || GetWindowThreadProcessId(popup, nullptr) != thread ||
        !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO, &active, sizeof(active), nullptr) ||
        !active || !GetGUIThreadInfo(thread, &info) || !(info.flags & GUI_INMENUMODE) ||
        info.hwndMenuOwner != owner || GetWindowThreadProcessId(GetForegroundWindow(), nullptr) != thread)
        return false;
    INPUT keys[2]{};
    keys[0].type = keys[1].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[1].ki.wVk = key;
    if (key == VK_UP || key == VK_DOWN || key == VK_HOME || key == VK_END)
        keys[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    keys[1].ki.dwFlags = keys[0].ki.dwFlags | KEYEVENTF_KEYUP;
    return SendInput(2, keys, sizeof(INPUT)) == 2;
}

inline bool choose_menu_edge(HWND owner, HWND popup, bool last, UINT expected) {
    MENUBARINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMenuBarInfo(popup, OBJID_CLIENT, 0, &info) || !info.hMenu) return false;
    const auto menu = info.hMenu;
    const int count = GetMenuItemCount(menu);
    const int index = last ? count - 1 : 0;
    if (count <= 0 || GetMenuItemID(menu, index) != expected) return false;
    const auto highlight = [&] {
        for (int i = 0; i < count; ++i) {
            const UINT state = GetMenuState(menu, i, MF_BYPOSITION);
            if (state != static_cast<UINT>(-1) && (state & MF_HILITE)) return i;
        }
        return -1;
    };
    // A newly opened submenu can have its first item highlighted but
    // ignore Home/End. Observe each arrow before moving to the next item.
    const int prior = highlight();
    int current = prior;
    const auto deadline = GetTickCount64() + 1500;
    for (int step = 0; current != index && step < count; ++step) {
        const WORD key = current < 0 ? (last ? VK_UP : VK_DOWN) : (last ? VK_DOWN : VK_UP);
        if (!menu_key(owner, popup, key)) return false;
        const int previous = current;
        while ((current = highlight()) < 0 || current == previous) {
            if (!IsWindowVisible(popup) || GetTickCount64() >= deadline) {
                std::fprintf(stderr, "Menu navigation failed rows=%d before=%d after=%d expected=%d\n",
                             count, previous, current, index);
                return false;
            }
            Sleep(10);
        }
    }
    if (current != index) return false;
    std::printf("Menu selection rows=%d before=%d highlighted=%d\n", count, prior, index);
    return menu_key(owner, popup, VK_RETURN);
}
} // namespace desktop_test
