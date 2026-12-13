#include "win/pin.hpp"
#include "win/pin_layout.hpp"
#include "win/shelf.hpp"

#include <commctrl.h>
#include <dwmapi.h>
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
    CaptureClipboard clipboard;
    Shelf shelf(owner, history, clipboard, prefs, [&](std::shared_ptr<const Image> image, int dpi) {
        source_dpi = dpi;
        pixels = {image->width(), image->height()};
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
    const auto original_pixels = std::make_shared<const Image>(source);
    Pin pin(owner, original_pixels, prefs, {}, [&](std::shared_ptr<const Image> result, bool) {
        copied = result == original_pixels && result->bounds() == source.bounds() &&
                 std::ranges::equal(source.pixels(), result->pixels());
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

Point frame_size(Rect frame) { return {frame.width(), frame.height()}; }

void change_display_dpi(HWND window, int dpi, Point size) {
    const auto frame = bounds(window);
    SIZE pending{frame.width(), frame.height()};
    expect(SendMessageW(window, WM_GETDPISCALEDSIZE, dpi, reinterpret_cast<LPARAM>(&pending)) &&
           pending.cx == size.x && pending.cy == size.y, "Report the intended size before a per-monitor DPI change");
    auto suggested = native(Rect{frame.left, frame.top, frame.left + size.x, frame.top + size.y});
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
    expect(frame_size(bounds(window)) == size, "Apply the physical dimensions from the DPI change");
}

void delayed_edge_drag(HWND window) {
    const auto frame = bounds(window);
    const Point origin{frame.left - 1, (frame.top + frame.bottom) / 2};
    auto band = WindowFromPoint({origin.x, origin.y});
    wchar_t name[32]{};
    expect(band && GetWindow(band, GW_OWNER) == window && GetClassNameW(band, name, 32) &&
           std::wstring_view(name) == L"WSnip.PinResizeBand", "Locate the pin's exterior resize handle");
    POINT local{origin.x, origin.y};
    expect(ScreenToClient(band, &local) && SetCursorPos(origin.x - 23, origin.y), "Queue an exterior drag");
    SendMessageW(band, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(local.x, local.y));
    expect(GetCapture() == window, "A delayed press outside the pin must retain its resize handle");
    POINT end{origin.x - 23, origin.y};
    expect(ScreenToClient(window, &end) && SetCursorPos(origin.x + 7, origin.y + 4),
           "Move the live cursor past the queued release");
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(end.x, end.y));
    const auto after = bounds(window);
    if (after.left != frame.left - 23 || after.right != frame.right)
        std::cout << "Exterior drag: left delta " << after.left - frame.left
                  << ", right delta " << after.right - frame.right << "\n";
    expect(!GetCapture() && after.left == frame.left - 23 && after.right == frame.right,
           "Resize by the full pointer travel between queued press and release");
}

void dpi_transitions(HWND owner, bool capture, bool delayed_input) {
    const auto area = work_area(screen_cursor());
    const auto center = handle_point(area, Handle::None);
    const int dpi = monitor_dpi(center), scaled = MulDiv(dpi, 3, 2);
    const Point dimensions{157, 109};
    Image source(dimensions.x, dimensions.y);
    for (int y = 0; y < source.height(); ++y) for (int x = 0; x < source.width(); ++x)
        source.row(y)[x] = 0xff000040u | (static_cast<uint32_t>(y) << 8) | (static_cast<uint32_t>(x) << 16);
    if (capture) source.row(0)[0] = 0;
    Preferences prefs;
    prefs.language = Language::English;
    Image copied;
    Pin pin(owner, source, prefs, {}, [&](std::shared_ptr<const Image> result, bool) {
        copied = *result;
        return true;
    });
    expect(pin.open({}, capture ? dpi : 0, Pin::CenterOnMonitor{center, 0}), "Open a pin for a display scale change");
    const auto window = pin.window();
    const auto scale = [&](Point size, int from, int to) {
        return capture ? Point{MulDiv(size.x, to, from), MulDiv(size.y, to, from)} : size;
    };
    const auto before = bounds(window);
    const Point pressed{before.left + 45, before.top + 38};
    const Point moved{pressed.x + 14, pressed.y + 9};
    const auto input = [=](HWND target, UINT msg, WPARAM buttons, Point point) {
        // Move the physical cursor ahead of each message, including the
        // motion that triggers a synchronous DPI change.
        const Point live = delayed_input ? Point{point.x + 11, point.y + 5} : point;
        expect(SetCursorPos(live.x, live.y), "Position the fixture pointer");
        POINT local{point.x, point.y};
        expect(ScreenToClient(target, &local), "Resolve the native client coordinate");
        SendMessageW(target, msg, buttons, MAKELPARAM(local.x, local.y));
    };
    input(window, WM_LBUTTONDOWN, MK_LBUTTON, pressed);
    expect(GetCapture() == window, "Keep mouse capture during a pin drag");
    input(window, WM_MOUSEMOVE, MK_LBUTTON, moved);
    const auto expected = scale(dimensions, dpi, scaled);
    change_display_dpi(window, scaled, expected);
    const Point fixed{moved.x - MulDiv(45, expected.x, dimensions.x), moved.y - MulDiv(38, expected.y, dimensions.y)};
    const auto after = bounds(window);
    if (after.left != fixed.x || after.top != fixed.y || GetCapture() != window)
        std::cout << "Pin scale " << dpi << " to " << scaled << ", delayed=" << delayed_input << ", offset "
                  << after.left - fixed.x << "," << after.top - fixed.y << ", attached=" << (GetCapture() == window) << "\n";
    expect(after.left == fixed.x && after.top == fixed.y && GetCapture() == window,
           "Preserve the point under the cursor through the DPI change");
    if (capture) {
        UpdateWindow(window);
        DwmFlush();
        const POINT expanded{after.right - 20, after.bottom - 20};
        expect(WindowFromPoint(expanded) == window, "Present the expanded per-pixel alpha surface on the desktop");
    }
    const Point continued{moved.x + 16, moved.y + 11};
    input(window, WM_MOUSEMOVE, MK_LBUTTON, continued);
    expect(bounds(window) == after.offset(16, 11), "Continuing the drag does not jump back to the old pixel offset");
    input(window, WM_LBUTTONUP, 0, continued);
    expect(!GetCapture() && bounds(window) == after.offset(16, 11), "Release the pin at the queued endpoint");

    SendMessageW(window, WM_MOUSEMOVE, 0, 0);
    const auto toolbar = FindWindowW(L"WSnip.PinTools", nullptr);
    expect(toolbar && GetWindow(toolbar, GW_OWNER) == window && bounds(toolbar).height() == MulDiv(30, scaled, 96),
           "Size the floating tools in DIPs on the destination display");
    const auto move_button = FindWindowExW(toolbar, nullptr, L"BUTTON", L"Move pin · Drag or use arrow keys");
    expect(move_button != nullptr, "Find the floating toolbar's move handle");
    const auto start = bounds(window);
    const auto grab = handle_point(bounds(move_button), Handle::None);
    const Point drag{grab.x + 13, grab.y + 7};
    input(move_button, WM_LBUTTONDOWN, MK_LBUTTON, grab);
    expect(GetCapture() == move_button, "Keep mouse capture on the floating move handle");
    input(move_button, WM_MOUSEMOVE, MK_LBUTTON, drag);
    change_display_dpi(window, dpi, dimensions);
    const Point scaled_grab{MulDiv(grab.x - start.left, dimensions.x, start.width()),
                            MulDiv(grab.y - start.top, dimensions.y, start.height())};
    const auto returned = bounds(window);
    expect(returned.left == drag.x - scaled_grab.x && returned.top == drag.y - scaled_grab.y &&
           GetCapture() == move_button && bounds(toolbar).height() == MulDiv(30, dpi, 96),
           "Keep dragging the same pin from the floating toolbar as both windows scale");
    input(move_button, WM_LBUTTONUP, 0, drag);
    expect(!GetCapture() && bounds(window) == returned, "Release the toolbar handle at the queued endpoint");
    SendMessageW(toolbar, WM_CLOSE, 0, 0);
    change_display_dpi(window, scaled, expected);
    SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    const auto zoomed = frame_size(bounds(window));
    expect(zoomed.x > expected.x && zoomed.y > expected.y, "Record a new zoom size at the destination DPI");
    for (int i = 0; i < 3; ++i) {
        change_display_dpi(window, dpi, scale(zoomed, scaled, dpi));
        change_display_dpi(window, scaled, zoomed);
    }

    const Rect crop{21, 17, 93, 74};
    const auto original_crop = source.crop(crop);
    const auto pre_crop = bounds(window);
    const auto x = [&](int edge) { return pre_crop.left + MulDiv(edge, pre_crop.width(), source.width()); };
    const auto y = [&](int edge) { return pre_crop.top + MulDiv(edge, pre_crop.height(), source.height()); };
    const Rect crop_frame{x(crop.left), y(crop.top), x(crop.right), y(crop.bottom)};
    pin.apply_crop(original_crop, crop);
    expect(bounds(window) == crop_frame, "Keep all four edges of the cropped image on their screen pixels");
    choose(window, L"Copy image");
    expect(copied.bounds() == original_crop.bounds() && std::ranges::equal(copied.pixels(), original_crop.pixels()),
           "Copy every original pixel in the crop after moving between scales");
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
        delayed_edge_drag(file.window());
        // The live pointer did not move between dispatches. A middle drag
        // queued earlier must still be distinguishable from a click.
        SendMessageW(file.window(), WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(60, 40));
        SendMessageW(file.window(), WM_MBUTTONUP, 0, MAKELPARAM(106, 40));
        expect(IsWindowVisible(file.window()), "Keep a pin open after a queued middle drag");
        SendMessageW(file.window(), WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(60, 40));
        expect(SetCursorPos(center.x, center.y), "Advance the pointer beyond a queued middle click");
        SendMessageW(file.window(), WM_MBUTTONUP, 0, MAKELPARAM(60, 40));
        expect(!IsWindowVisible(file.window()), "Close on a stationary middle click even when the pointer has since moved");
    }
    shelf_note(owner);
    exercise(owner, false);
    exercise(owner, true);
    for (bool delayed : {false, true}) {
        dpi_transitions(owner, true, delayed);
        dpi_transitions(owner, false, delayed);
    }
    verify_pin_annotation_desktop(owner);
    std::cout << "Shelf note raster, per-monitor pin sizing and drag anchors, fit, opacity, original pixel copy, annotation re-entry and crop passed\n";
}
