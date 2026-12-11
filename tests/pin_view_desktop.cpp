#include "win/pin.hpp"
#include "win/pin_layout.hpp"
#include "win/shelf.hpp"

#include <commctrl.h>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void expect(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

void pump(DWORD milliseconds) {
    const auto until = GetTickCount64() + milliseconds;
    do {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < until);
}

Rect bounds(HWND window) {
    RECT r{};
    expect(GetWindowRect(window, &r), "Read pin bounds");
    return rect(r);
}

bool click_choice(DWORD thread, std::wstring_view label, bool checked) {
    for (HWND popup{}; (popup = FindWindowExW(nullptr, popup, L"#32768", nullptr));) {
        if (!IsWindowVisible(popup) || GetWindowThreadProcessId(popup, nullptr) != thread) continue;
        MENUBARINFO info{};
        info.cbSize = sizeof(info);
        if (!GetMenuBarInfo(popup, OBJID_CLIENT, 0, &info) || !info.hMenu) continue;
        for (int i = 0; i < GetMenuItemCount(info.hMenu); ++i) {
            wchar_t text[120]{};
            GetMenuStringW(info.hMenu, i, text, static_cast<int>(std::size(text)), MF_BYPOSITION);
            if (label != text) continue;
            RECT r{};
            const bool marked = (GetMenuState(info.hMenu, i, MF_BYPOSITION) & MF_CHECKED) != 0;
            if (marked != checked || !GetMenuItemRect(popup, info.hMenu, i, &r) ||
                !SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2)) return false;
            INPUT click[2]{};
            click[0].type = click[1].type = INPUT_MOUSE;
            click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            return SendInput(2, click, sizeof(INPUT)) == 2;
        }
    }
    return false;
}

void choose(HWND pin, std::wstring_view label, bool checked = false) {
    const auto thread = GetCurrentThreadId();
    auto driver = std::async(std::launch::async, [=] {
        const auto until = GetTickCount64() + 2400;
        do {
            if (click_choice(thread, label, checked)) return true;
            Sleep(25);
        } while (GetTickCount64() < until);
        PostMessageW(pin, WM_CANCELMODE, 0, 0);
        return false;
    });
    SendMessageW(pin, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(pin), MAKELPARAM(-1, -1));
    expect(driver.get(), "Select the named action and verify its check mark in the native pin menu");
    pump(45);
}

void keyboard_reset(HWND pin) {
    SendMessageW(pin, WM_KEYDOWN, VK_F10, 1);
    const auto toolbar = GetForegroundWindow();
    expect(toolbar && GetParent(GetFocus()) == toolbar && toolbar == FindWindowW(L"WSnip.PinTools", nullptr),
           "F10 gives keyboard focus to a pin tool");
    INPUT keys[4]{};
    for (auto& key : keys) key.type = INPUT_KEYBOARD;
    keys[0].ki.wVk = keys[3].ki.wVk = VK_CONTROL;
    keys[1].ki.wVk = keys[2].ki.wVk = '0';
    keys[2].ki.dwFlags = keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    expect(SendInput(4, keys, sizeof(INPUT)) == 4, "Send Ctrl+0 to the focused toolbar");
    pump(160);
}

void shelf_note(HWND owner) {
    GUID id{};
    wchar_t key[39]{};
    expect(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, 39), "Allocate a private shelf fixture");
    const auto root = std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-note-test-") + key);
    expect(std::filesystem::create_directory(root), "Create the shelf test directory");
    struct Remove { std::filesystem::path path; ~Remove() { std::error_code ec; std::filesystem::remove_all(path, ec); } } remove{root};
    CaptureHistory history(root / L"History");
    ShelfItems items(shelf_items_path(history.directory()));
    expect(items.add_text(L"Native note"), "Store the fixture note");
    Preferences prefs;
    prefs.language = Language::English;
    Point pixels{};
    int source_dpi = 0;
    Shelf shelf(owner, history, prefs, [&](Image image, int dpi) {
        source_dpi = dpi;
        pixels = {image.width(), image.height()};
    }, {}, {});
    expect(shelf.open(true, false), "Open the shelf containing the fixture note");
    const auto list = FindWindowExW(shelf.window(), nullptr, WC_LISTVIEWW, nullptr);
    const auto pin = FindWindowExW(shelf.window(), nullptr, L"BUTTON", L"Pin");
    expect(list && ListView_GetItemCount(list) == 1 && pin, "Find the shelf note and Pin button");
    ListView_SetItemState(list, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
    const int dpi = monitor_dpi(screen_cursor());
    SendMessageW(pin, BM_CLICK, 0, 0);
    expect(source_dpi == dpi && pixels == Point{MulDiv(240, dpi, 96), MulDiv(82, dpi, 96)},
           "Shelf pinning supplies the note raster and its monitor DPI together");
}

void exercise(HWND owner, bool chinese) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    const auto area = work_area(screen_cursor());
    const auto center = handle_point(area, Handle::None);
    const int dpi = monitor_dpi(center);
    const Point size = chinese ? Point{180, 95} : Point{area.width() + 300, 240};
    const int source_dpi = chinese ? MulDiv(dpi, 3, 2) : dpi;
    const Point original = chinese ? Point{120, 63} : size;
    Image source(size.x, size.y, 0xff2b829au);
    if (chinese) source.row(0)[0] = 0;
    bool copied = false;
    Pin pin(owner, source, prefs, {}, [&](const Image& result, bool) {
        copied = result.bounds() == source.bounds() && std::ranges::equal(source.pixels(), result.pixels());
        return copied;
    });
    expect(pin.open({}, source_dpi, Pin::CenterOnMonitor{center, 0}), "Open the test pin");
    const auto window = pin.window();
    const auto fitted = fitted_pin_frame(original, area, dpi);
    expect(bounds(window) == fitted, "Center the initial image at its fitted size");
    const auto half = prefs.label(L"切换半透明对照 (55%)", L"Toggle 55% opacity");
    choose(window, half);
    BYTE opacity{};
    DWORD flags{};
    if (!chinese) expect(GetLayeredWindowAttributes(window, nullptr, &opacity, &flags) &&
                         (flags & LWA_ALPHA) && opacity == 140, "Apply a 55% window opacity");
    SetWindowPos(window, nullptr, area.left + 40, area.top + 45, 120, 60, SWP_NOZORDER | SWP_NOACTIVATE);
    choose(window, prefs.label(L"自适应屏幕大小", L"Fit to screen"));
    expect(bounds(window) == fitted, "Fit and recenter a moved, resized image");
    choose(window, half, true);
    if (!chinese) expect(!(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED), "Toggle the opaque image back to full opacity");
    choose(window, half);
    if (chinese) choose(window, L"重置 100% 大小与不透明\tCtrl+0");
    else keyboard_reset(window);
    const auto restored = bounds(window);
    expect(restored.width() == original.x && restored.height() == original.y, "Restore the source logical size on the current display");
    if (!chinese) expect(!(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED), "Restore full opacity with the keyboard command");
    else expect((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_LAYERED) != 0, "Retain per-pixel image alpha when restoring opacity");
    choose(window, prefs.label(L"复制图片", L"Copy image"));
    expect(copied, "Copy the unchanged original pixels after fit, reset and opacity changes");
}
} // namespace

void verify_pin_annotation_desktop(HWND owner);

void verify_pin_view_desktop() {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    const auto owner = CreateWindowW(L"STATIC", L"WSnip pin view fixture", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        40, 40, 240, 140, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    expect(owner != nullptr, "Open the fixture host");
    struct Cleanup { HWND w; ~Cleanup() { DestroyWindow(w); } } cleanup{owner};
    const auto area = work_area(screen_cursor());
    const auto center = handle_point(area, Handle::None);
    const int dpi = monitor_dpi(center);
    expect(capture_dpi({center.x, center.y, center.x + 1, center.y + 1}) == dpi, "Read a single source monitor DPI");
    {
        Preferences prefs;
        Pin file(owner, Image(151, 87, 0xff2b829au), prefs);
        expect(file.open({}) && file.source_dpi() == 0 &&
               bounds(file.window()) == fitted_pin_frame({151, 87}, area, dpi), "Open a raw bitmap centered, pixel-for-pixel");
    }
    shelf_note(owner);
    exercise(owner, false);
    exercise(owner, true);
    verify_pin_annotation_desktop(owner);
    std::cout << "Shelf note raster and DPI, native pin menus, fit, original size, comparison opacity, keyboard reset, original pixel copy, annotation re-entry and crop passed\n";
}
