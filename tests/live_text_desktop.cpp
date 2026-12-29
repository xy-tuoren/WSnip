#include "core/geometry.hpp"
#include "win/ocr_worker.hpp"
#include "win/capture_worker.hpp"
#include "win/annotation_view.hpp"
#include "win/ocr_engine.hpp"
#include "win/history_preview.hpp"
#include "win/shelf.hpp"
#include <shlobj.h>
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/pin.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

HistoryPreview* history_preview;

void pump(int ms = 0) {
    const auto deadline = GetTickCount64() + ms;
    do {
        MSG event{};
        while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
            if (history_preview && history_preview->route(event)) continue;
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        if (GetTickCount64() < deadline) MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
}

void key(WORD code, bool down) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = code;
    input.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    require(SendInput(1, &input, sizeof(input)) == 1, "SendInput key");
    pump(25);
}

void send_mouse(DWORD event) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = event;
    require(SendInput(1, &input, sizeof(input)) == 1, "SendInput mouse");
}

void mouse(DWORD event) {
    send_mouse(event);
    pump(30);
}

void click() {
    mouse(MOUSEEVENTF_LEFTDOWN);
    mouse(MOUSEEVENTF_LEFTUP);
}

void move(Point screen) {
    require(SetCursorPos(screen.x, screen.y) != FALSE, "Move desktop cursor");
    pump(35);
}

Point center(Rect box) { return handle_point(box, Handle::None); }

std::wstring clipboard() {
    std::wstring text;
    const auto deadline = GetTickCount64() + 750;
    while (!OpenClipboard(nullptr)) {
        if (GetLastError() != ERROR_ACCESS_DENIED || GetTickCount64() >= deadline) return text;
        pump(15);
    }
    const auto data = GetClipboardData(CF_UNICODETEXT);
    if (const auto bytes = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr) {
        text = bytes;
        GlobalUnlock(data);
    }
    CloseClipboard();
    return text;
}

std::wstring acc_value(HWND pin, bool name = false) {
    ComPtr<IAccessible> provider;
    if (FAILED(AccessibleObjectFromWindow(pin, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
            reinterpret_cast<void**>(provider.GetAddressOf())))) return {};
    VARIANT child{};
    child.vt = VT_I4;
    child.lVal = CHILDID_SELF;
    BSTR value{};
    if (name) provider->get_accName(child, &value);
    else provider->get_accValue(child, &value);
    const std::wstring text = value ? value : L"";
    SysFreeString(value);
    return text;
}

void copy() {
    key(VK_CONTROL, true);
    key('C', true);
    key('C', false);
    key(VK_CONTROL, false);
}

bool cursor_at(HWND window, Point at, HCURSOR expected) {
    POINT pointer{};
    if (!GetCursorPos(&pointer) || point(pointer) != at || WindowFromPoint(pointer) != window) return false;
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    if (GetCursorInfo(&cursor) && cursor.hCursor == expected) return true;
    // Hosted desktops can preserve the last global cursor from the previous desktop.
    return SendMessageW(window, WM_SETCURSOR, reinterpret_cast<WPARAM>(window),
                        MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)) == TRUE && GetCursor() == expected;
}

COLORREF composited_pixel(Point at) {
    DwmFlush();
    ScreenGrabber grabber({at.x, at.y, at.x + 1, at.y + 1});
    require(grabber.sample(), "Sample the composited pin");
    const uint32_t pixel = grabber.image().row(0)[0];
    return RGB(pixel >> 16, pixel >> 8, pixel);
}

template<class Predicate>
COLORREF await_composited_pixel(Point at, Predicate matches, const char* failure) {
    const auto deadline = GetTickCount64() + 1200;
    do {
        const auto pixel = composited_pixel(at);
        if (matches(pixel)) return pixel;
        pump(20);
    } while (GetTickCount64() < deadline);
    throw std::runtime_error(failure);
}

void verify_contrast_border(HWND pin, Point inner, int direction, bool idle) {
    const auto dpi = static_cast<int>(GetDpiForWindow(pin));
    const Point outer{inner.x + direction * (dip(2, dpi) - 1), inner.y};
    const auto matches = [](COLORREF expected) {
        // A resize mask with alpha 1 can be composited over the border.
        return [=](COLORREF value) {
            return std::abs(GetRValue(expected) - GetRValue(value)) <= 1 &&
                   std::abs(GetGValue(expected) - GetGValue(value)) <= 1 &&
                   std::abs(GetBValue(expected) - GetBValue(value)) <= 1;
        };
    };
    const auto foreground = GetSysColor(idle ? COLOR_WINDOWTEXT : COLOR_HIGHLIGHT);
    const auto backing = GetSysColor(idle ? COLOR_WINDOW : COLOR_HIGHLIGHTTEXT);
    await_composited_pixel(inner, matches(foreground), "Inner pin edge follows the system foreground");
    await_composited_pixel(outer, matches(backing), "Outer pin edge follows its system contrast partner");
}

void pin_glow_round(HWND host, const Graphics& graphics, Preferences prefs) {
    const Rect place{188, 174, 428, 338};
    Image image(place.width(), place.height(), 0xff914630u);
    FinishStyle rounding;
    rounding.radius = 24;
    image = render_export(graphics, image, image.bounds(), {}, rounding);
    const double expected = 24.0 / (place.height() / 2);
    require(std::abs(pin_corner_ratio(image) - expected) < 0.04, "Rounded PNG alpha determines the glow radius");
    Image shadow(place.width(), place.height(), 0);
    std::fill_n(shadow.row(shadow.height() / 2) + 2, shadow.width() - 4, 0xffffffffu);
    require(pin_corner_ratio(shadow) == 0, "A transparent border is not a rounded screenshot");

    int changed = -1;
    prefs.pin_glow_percent = default_pin_glow;
    Pin pin(host, std::move(image), prefs, {}, {}, [&](int value) { changed = value; });
    move({94, 125});
    SetForegroundWindow(host);
    const Point near_left{place.left - 1, center(place).y};
    const Point far_left{place.left - dip(6, static_cast<int>(GetDpiForWindow(host))), center(place).y};
    const auto window_at = [](Point p) { return WindowFromPoint({p.x, p.y}); };
    const auto hit_band = [&](Point p) {
        const auto hit = window_at(p);
        wchar_t name[32]{};
        return hit && GetWindow(hit, GW_OWNER) == pin.window() && GetClassNameW(hit, name, 32) &&
            wcscmp(name, L"WSnip.PinResizeBand") == 0;
    };
    const auto pixel = composited_pixel;
    const auto backdrop = pixel(near_left);
    const auto below_image = pixel(center(place));
    const auto near_target = window_at(near_left);
    const auto far_target = window_at(far_left);
    const auto corner_target = window_at({place.left, place.top});
    const auto center_target = window_at(center(place));
    require(pin.open(place), "Open rounded pin with glow");
    pump(80);
    RECT frame{};
    GetWindowRect(pin.window(), &frame);
    require(rect(frame) == place, "Glow leaves the pin's original pixel rectangle unchanged");
    const bool contrast = high_contrast();
    if (contrast) verify_contrast_border(pin.window(), near_left, -1, true);
    const auto idle = contrast ? COLORREF{} :
        await_composited_pixel(near_left, [=](COLORREF value) { return value != backdrop; },
                               "Idle glow is visible just outside the image");
    require(hit_band(near_left), "The outer four DIP take resize input");
    require(window_at(far_left) == far_target, "The glow beyond the resize band stays click-through");
    require(window_at({place.left, place.top}) == corner_target, "A transparent corner outside the round grip stays click-through");
    await_composited_pixel(center(place), [](COLORREF value) { return value == RGB(145, 70, 48); },
                           "Glow leaves interior image pixels untouched");

    for (const int dpi : {96, 144}) {
        const auto bounds = place.offset(-500, -500);
        const auto reach = dip(4, dpi);
        require(pin_resize_grip(bounds, {bounds.left - reach, center(bounds).y}, dpi, 0) == Handle::W,
                "The square grip spans four DIP at each scale on a negative origin");
        require(pin_resize_grip(bounds, {bounds.left - reach - 1, center(bounds).y}, dpi, 0) == Handle::None,
                "The hit region stops outside the four DIP band");
        for (const auto edge : handles)
            require(pin_resize_grip(bounds, handle_point(bounds, edge, 24), dpi, expected) == edge,
                    "Each rounded corner and edge selects the matching resize direction");
        require(pin_resize_grip(bounds, center(bounds), dpi, expected) == Handle::None, "The center is free for text and movement");
    }

    move(near_left);
    const auto grip = window_at(near_left);
    require(hit_band(near_left) && cursor_at(grip, near_left, LoadCursorW(nullptr, IDC_SIZEWE)),
            "Exterior edge shows a resize cursor");
    mouse(MOUSEEVENTF_LEFTDOWN);
    mouse(MOUSEEVENTF_LEFTUP);
    GetWindowRect(pin.window(), &frame);
    require(rect(frame) == place, "Clicking the outer band does not resize the pin");
    mouse(MOUSEEVENTF_LEFTDOWN);
    move({near_left.x - 30, near_left.y});
    mouse(MOUSEEVENTF_LEFTUP);
    GetWindowRect(pin.window(), &frame);
    const int resized_height = MulDiv(place.height(), place.width() + 30, place.width());
    require(frame.left == place.left - 30 && frame.right == place.right && frame.bottom - frame.top == resized_height,
            "An exterior drag preserves aspect ratio and moves the grabbed edge by the pointer delta");
    require(GetCapture() == nullptr && GetForegroundWindow() == host, "Exterior resize releases capture without activating the pin");
    SetWindowPos(pin.window(), nullptr, place.left, place.top, place.width(), place.height(), SWP_NOACTIVATE | SWP_NOZORDER);

    move(center(place));
    if (contrast) verify_contrast_border(pin.window(), near_left, -1, false);
    const auto active = contrast ? COLORREF{} :
        await_composited_pixel(near_left, [=](COLORREF value) { return value != idle && GetBValue(value) > GetRValue(value); },
                               "Hover changes the idle edge to blue");
    require(GetForegroundWindow() == host, "Glow and hover tools preserve foreground focus");
    BYTE previous[256]{};
    require(GetKeyboardState(previous) != FALSE, "Read fixture's thread keyboard state");
    BYTE modifiers[256]{};
    std::ranges::copy(previous, modifiers);
    modifiers[VK_MENU] |= 0x80;
    require(SetKeyboardState(modifiers) != FALSE, "Set Alt for a window-directed wheel event");
    SendMessageW(pin.window(), WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    SetKeyboardState(previous);
    require(changed == default_pin_glow + 8, "Alt+wheel increments glow by eight percentage points");
    GetWindowRect(pin.window(), &frame);
    require(rect(frame) == place, "Alt+wheel leaves the pin position and size unchanged");

    pin.set_passthrough(true);
    pump(60);
    if (contrast) {
        const auto dimmed = pixel(center(place));
        require(below_image == RGB(145, 70, 48) || dimmed != RGB(145, 70, 48),
                "Click-through still dims the pinned image in high contrast");
        verify_contrast_border(pin.window(), near_left, -1, false);
        std::cout << "Click-through preserves both system contrast colors around a dimmed image\n";
    }
    else await_composited_pixel(near_left, [=](COLORREF value) { return value != active && GetBValue(value) > GetRValue(value); },
                                "Click-through mode keeps a softer blue outline");
    require(window_at(center(place)) == center_target && window_at(near_left) == near_target,
            "Click-through releases the image and resize band to the window below");
    pin.show(false);
    pump(60);
    struct GlowSurfaces { HWND pin; bool found; } surfaces{pin.window(), false};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM value) -> BOOL {
        auto& result = *reinterpret_cast<GlowSurfaces*>(value);
        wchar_t name[32]{};
        if (GetWindow(window, GW_OWNER) == result.pin && GetClassNameW(window, name, 32) &&
            (wcscmp(name, L"WSnip.PinGlow") == 0 || wcscmp(name, L"WSnip.PinResizeBand") == 0)) {
            result.found = true;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&surfaces));
    require(!surfaces.found && !IsWindowVisible(pin.window()), "Hiding a pin destroys the glow surfaces");
    const auto hidden_backdrop = pixel(far_left);
    pin.set_passthrough(false);
    prefs.pin_glow_percent = 0;
    move({94, 125});
    pin.reload_glow_preference();
    pin.show(true);
    pump(60);
    require(pixel(far_left) == hidden_backdrop, "A zero-strength preference suppresses idle glow");
    require(hit_band(near_left), "Zero idle glow keeps the exterior resize band available");
    Pin above(host, Image(88, 96, 0xff186048u), prefs);
    require(above.open({153, 210, 241, 306}), "Open a second pin overlapping the first pin's edge");
    const auto green = [](COLORREF value) { return value == RGB(24, 96, 72); };
    await_composited_pixel(near_left, green, "The newer pin is above the first one's edge");
    move(center(place));
    await_composited_pixel(near_left, green, "The first pin's hover glow stays below the pin in front");
    require(window_at(near_left) == above.window(), "A rear pin's resize band leaves the pin in front reachable");
    if (contrast) verify_contrast_border(pin.window(), {place.right, center(place).y}, 1, false);
    else require(pixel({place.right, center(place).y}) != pixel({place.right + 16, center(place).y}),
                 "Hover retains a visible outline at zero idle strength");
    const auto center_before_snap = center(place);
    RECT other{};
    GetWindowRect(above.window(), &other);
    mouse(MOUSEEVENTF_LEFTDOWN);
    move({center_before_snap.x + other.right - place.left + 3, center_before_snap.y});
    mouse(MOUSEEVENTF_LEFTUP);
    GetWindowRect(pin.window(), &frame);
    require(frame.left == other.right && rect(frame).width() == place.width(), "Moving a pin snaps the actual image edges together");
    const auto middle = center(rect(frame));
    move(middle);
    mouse(MOUSEEVENTF_MIDDLEDOWN);
    move({middle.x + 16, middle.y});
    mouse(MOUSEEVENTF_MIDDLEUP);
    require(IsWindowVisible(pin.window()), "A middle click with pointer movement leaves the pin open");
    mouse(MOUSEEVENTF_MIDDLEDOWN);
    require(IsWindowVisible(pin.window()), "A middle press does not close until release");
    mouse(MOUSEEVENTF_MIDDLEUP);
    require(!IsWindowVisible(pin.window()) && GetForegroundWindow() == host, "A stationary middle click closes the pin without taking focus");
    std::cout << "Pin glow and exterior resize pass rounded alpha, DPI geometry, cursor, drag, click-through, stacking and hide\n";
}

void pin_round(HWND host, const Image& input, const OcrResult& ocr, const Preferences& prefs, bool transparent) {
    const Rect position{180, 140, 180 + input.width(), 140 + input.height()};
    auto image = input;
    if (transparent) for (int y = 0; y < 14; ++y) std::fill_n(image.row(y), image.width(), 0);
    Pin pin(host, std::move(image), prefs);
    move({70, 70});
    SetForegroundWindow(host);
    SetFocus(host);
    require(pin.open(position), "Show native pin");
    pump(100);
    require(GetForegroundWindow() == host, "Showing a pin must preserve the active window");
    RECT frame{};
    GetWindowRect(pin.window(), &frame);
    auto at = [&](Rect expected) { const auto p = center(expected); return Point{frame.left + p.x, frame.top + p.y}; };
    const auto hover = at(ocr.lines[0].words[1].bounds);
    const auto target = at(ocr.lines[1].words[0].bounds);
    move(hover);
    const auto limit = GetTickCount64() + 10000;
    const auto text_cursor = LoadCursorW(nullptr, IDC_IBEAM);
    while (GetTickCount64() < limit && !cursor_at(pin.window(), hover, text_cursor)) pump(30);
    require(GetTickCount64() < limit && GetForegroundWindow() == host, "On-demand OCR hover reaches the text cursor without moving focus");
    const auto below_word = frame.top + ocr.lines[0].words[1].bounds.bottom + 2;
    move({hover.x, below_word});
    click();
    click();
    require(IsWindowVisible(pin.window()), "An ordinary double-click in the protected word margin keeps the pin open");
    move(hover);
    const auto before = composited_pixel(hover);
    mouse(MOUSEEVENTF_LEFTDOWN);
    move(target);
    mouse(MOUSEEVENTF_LEFTUP);
    require(GetForegroundWindow() == pin.window() && GetFocus() == pin.window(), "An explicit word click activates keyboard selection");
    await_composited_pixel(hover, [=](COLORREF value) { return value != before; },
                           "Selection highlight must cover the displayed word");
    copy();
    require(clipboard() == L"WORD\r\nSECOND", "Mouse selects just the requested range across lines");
    require(acc_value(pin.window(), true) == L"Text on pin", "Accessible text canvas name");
    require(acc_value(pin.window()) == L"WORD\r\nSECOND", "Accessible selected text");
    key(VK_SHIFT, true);
    key(VK_RIGHT, true);
    key(VK_RIGHT, false);
    key(VK_SHIFT, false);
    copy();
    require(clipboard() == L"WORD\r\nSECOND ROW", "Shift+Right extends the range");
    key(VK_CONTROL, true);
    key('A', true);
    key('A', false);
    key(VK_CONTROL, false);
    copy();
    require(clipboard() == L"FIRST WORD\r\nSECOND ROW", "Ctrl+A selects all words");
    key(VK_ESCAPE, true);
    key(VK_ESCAPE, false);
    require(acc_value(pin.window()).empty(), "Esc clears selected text");
    key(VK_RIGHT, true);
    key(VK_RIGHT, false);
    RECT nudged{};
    GetWindowRect(pin.window(), &nudged);
    require(nudged.left == frame.left + 1 && nudged.top == frame.top,
            "After clearing text selection, arrow keys nudge the focused pin by 1px");
    key(VK_LEFT, true);
    key(VK_LEFT, false);
    GetWindowRect(pin.window(), &nudged);
    require(nudged.left == frame.left && nudged.top == frame.top,
            "Opposite arrow key nudges the focused pin back to its original position");
    move(hover);
    key(VK_MENU, true);
    mouse(MOUSEEVENTF_LEFTDOWN);
    move({hover.x + 48, hover.y + 31});
    mouse(MOUSEEVENTF_LEFTUP);
    key(VK_MENU, false);
    RECT moved{};
    GetWindowRect(pin.window(), &moved);
    require(moved.left - frame.left == 48 && moved.top - frame.top == 31, "Alt+drag over a word moves the pin");
    auto new_image = Image(input.width(), input.height(), 0xffffffffu);
    new_image.row(8)[12] = 0xff812673u;
    pin.apply(new_image);
    pump(250);
    copy();
    require(IsClipboardFormatAvailable(CF_DIBV5) && !IsClipboardFormatAvailable(CF_UNICODETEXT),
            "After replacing pixels, Ctrl+C copies the image instead of stale words");
    require(SetForegroundWindow(pin.window()), "Focus the pin before sending its action keys");
    SetFocus(pin.window());
    key('H', true);
    key('H', false);
    require(pin.image().row(8)[new_image.width() - 13] == 0xff812673u, "H flips a keyboard-focused pin");
    key('P', true);
    key('P', false);
    require(pin.passing_mouse(), "P enables click-through on a keyboard-focused pin");
    require(WindowFromPoint({hover.x + 48, hover.y + 31}) != pin.window(), "Click-through stays active over the former word");
    std::cout << (transparent ? "Layered pin" : "Opaque pin") << " passes hover, text range, pixels, keyboard, accessibility, drag, and replacement\n";
}

void pin_close_round(HWND host, const Image& input, const OcrResult& ocr, const Preferences& prefs) {
    const Rect place{184, 154, 184 + input.width(), 154 + input.height()};
    const Point blank{center(place).x, place.bottom - 26};
    const auto word = center(ocr.lines[0].words[1].bounds.offset(place.left, place.top));
    {
        Pin pin(host, input, prefs);
        move({70, 70});
        require(pin.open(place), "Open pin for close gestures");
        move(blank);
        click();
        click();
        require(IsWindowVisible(pin.window()), "A double-click during the first OCR scan keeps the pin open");
        move(word);
        const auto until = GetTickCount64() + 7000;
        const auto text_cursor = LoadCursorW(nullptr, IDC_IBEAM);
        while (!cursor_at(pin.window(), word, text_cursor)) {
            require(GetTickCount64() < until, "Wait for OCR to settle before the close gesture");
            pump(25);
        }
        click();
        require(!acc_value(pin.window()).empty(), "Select a word before testing dismissal");
        move(blank);
        click();
        click();
        require(IsWindowVisible(pin.window()) && acc_value(pin.window()).empty(), "Clearing text with a double-click keeps the pin open");
        const Point shifted{blank.x + 19, blank.y};
        mouse(MOUSEEVENTF_LEFTDOWN);
        move(shifted);
        mouse(MOUSEEVENTF_LEFTUP);
        require(IsWindowVisible(pin.window()), "Moving the pin cancels a pending double-click close");
        // The first release and a much later press reach the message loop
        // together. They must still count as two separate clicks.
        mouse(MOUSEEVENTF_LEFTDOWN);
        send_mouse(MOUSEEVENTF_LEFTUP);
        Sleep(GetDoubleClickTime() + 100);
        pump();
        require(IsWindowVisible(pin.window()) && GetCapture() != pin.window(),
                "The first stationary click after a drag keeps the pin open");
        click();
        require(IsWindowVisible(pin.window()), "Two widely spaced clicks do not dismiss a busy pin");
        // Queue the second click promptly, then simulate a busy UI thread.
        // The click interval must be measured when the events were generated.
        send_mouse(MOUSEEVENTF_LEFTDOWN);
        Sleep(GetDoubleClickTime() + 100);
        pump(30);
        const bool captured = GetCapture() == pin.window() && IsWindowVisible(pin.window());
        mouse(MOUSEEVENTF_LEFTUP);
        require(captured, "The second down keeps the pin open until release");
        require(!IsWindowVisible(pin.window()), "Two clean clicks close the pin even if dispatch was delayed");
    }
    {
        Pin pin(host, input, prefs);
        require(pin.open(place), "Open a new pin for Alt+double-click");
        move(word);
        key(VK_MENU, true);
        click();
        click();
        key(VK_MENU, false);
        require(!IsWindowVisible(pin.window()), "Alt+double-click can close a pin over text");
    }
    {
        Pin pin(host, input, prefs);
        require(pin.open(place), "Open a pin for keyboard close");
        require(SetForegroundWindow(pin.window()), "Explicitly focus the pin for keyboard commands");
        RECT before_nudge{}, after_nudge{};
        GetWindowRect(pin.window(), &before_nudge);
        const int coarse = dip(10, static_cast<int>(GetDpiForWindow(pin.window())));
        key(VK_RIGHT, true);
        key(VK_RIGHT, false);
        key(VK_DOWN, true);
        key(VK_DOWN, false);
        GetWindowRect(pin.window(), &after_nudge);
        require(after_nudge.left == before_nudge.left + 1 && after_nudge.top == before_nudge.top + 1,
                "Plain arrow keys nudge a focused pin by 1px");
        key(VK_SHIFT, true);
        key(VK_RIGHT, true);
        key(VK_RIGHT, false);
        key(VK_UP, true);
        key(VK_UP, false);
        key(VK_SHIFT, false);
        GetWindowRect(pin.window(), &after_nudge);
        require(after_nudge.left == before_nudge.left + 1 + coarse && after_nudge.top == before_nudge.top + 1 - coarse,
                "Shift+arrow nudges a focused pin by 10 DIP");
        key('R', true);
        key('R', false);
        require(pin.image().width() == input.height() && pin.image().height() == input.width(), "R rotates the focused pin");
        key(VK_ESCAPE, true);
        key(VK_ESCAPE, false);
        require(!IsWindowVisible(pin.window()), "Esc closes a focused pin with no text selection");
    }
    std::cout << "Pin close passes delayed input, text guards, drag cancellation, Alt override and keyboard focus\n";
}

void history_round(HWND host, const Image& input, const OcrResult& ocr, Preferences& prefs) {
    GUID guid{};
    wchar_t name[39]{};
    require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, name, static_cast<int>(std::size(name))), "Name history fixture");
    struct ScratchDirectory {
        std::filesystem::path path;
        ~ScratchDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
    } scratch{std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-text-test-") + name)};
    CaptureHistory history(scratch.path);
    require(history.record(Image(412, 227, 0xff98562fu)), "Store different second capture");
    pump(30);
    require(history.record(Image(input)), "Store fixture screenshot");
    CaptureClipboard captures;
    captures.open(host, false);
    struct CloseClipboardOwner {
        CaptureClipboard& clipboard;
        HWND host;
        ~CloseClipboardOwner() { clipboard.close(host); }
    } close{captures, host};
    HistoryPreview dialog(host, history, captures, prefs, {});
    history_preview = &dialog;
    struct Unroute { ~Unroute() { history_preview = nullptr; } } unroute;
    move({210, 105});
    const auto entries = history.recent();
    require(entries.size() == 2 && entries.front().size == Point{input.width(), input.height()} && dialog.present(entries, 0),
            "Open recent native history preview");
    pump(250);
    require(GetForegroundWindow() == dialog.window(), "History window has key focus");
    RECT client{};
    GetClientRect(dialog.window(), &client);
    const auto dpi = static_cast<int>(GetDpiForWindow(dialog.window()));
    const int margin = dip(12, dpi);
    const auto placement = aspect_fit_rect({margin, margin, client.right - margin, client.bottom - margin - dip(28, dpi) * 2},
                                          {input.width(), input.height()});
    auto at = [&](Rect expected) {
        const auto word = center(image_text_placement(expected, {input.width(), input.height()}, placement));
        POINT screen{word.x, word.y};
        ClientToScreen(dialog.window(), &screen);
        return point(screen);
    };
    const auto word = at(ocr.lines[0].words[1].bounds);
    move(word);
    const auto limit = GetTickCount64() + 10000;
    const auto text_cursor = LoadCursorW(nullptr, IDC_IBEAM);
    while (GetTickCount64() < limit && !cursor_at(dialog.window(), word, text_cursor)) pump(30);
    require(GetTickCount64() < limit, "Fitted preview word uses an I-beam");
    mouse(MOUSEEVENTF_LEFTDOWN);
    move(at(ocr.lines[1].words[0].bounds));
    mouse(MOUSEEVENTF_LEFTUP);
    copy();
    require(clipboard() == L"WORD\r\nSECOND", "History live range maps through the letterboxed fit");
    require(acc_value(dialog.window(), true) == L"Text in capture preview", "History accessible name");
    require(acc_value(dialog.window()) == L"WORD\r\nSECOND", "History announces selected text");
    key(VK_RIGHT, true);
    key(VK_RIGHT, false);
    pump(300);
    copy();
    pump(300);
    require(IsClipboardFormatAvailable(CF_DIBV5) && !IsClipboardFormatAvailable(CF_UNICODETEXT) &&
            IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)),
            "Changing history entries discards words and offers the image to editors and Explorer");
    const auto pasted = paste_image(host);
    require(pasted.bounds() == Rect{0, 0, 412, 227} && pasted.row(0)[0] == 0xff98562fu,
            "Preview copy retains the original pixels after switching entries");
    key(VK_LEFT, true);
    key(VK_LEFT, false);
    pump(300);
    key(VK_CONTROL, true);
    key('A', true);
    key('A', false);
    key(VK_CONTROL, false);
    pump(200);
    copy();
    require(clipboard() == L"FIRST WORD\r\nSECOND ROW", "History accepts keyboard-only selection");
    SendMessageW(dialog.window(), WM_CLOSE, 0, 0);
    pump(100);
    std::cout << "History preview passes fit mapping, range copy, accessibility, entry reset, and keyboard select all\n";
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
    require(InitCommonControlsEx(&controls), "Load shelf controls");
    {
        Shelf shelf(host, history, captures, prefs, {}, {}, {});
        require(shelf.open(true, true), "Open the shelf with recent captures");
        const auto list = FindWindowExW(shelf.window(), nullptr, WC_LISTVIEWW, nullptr);
        const auto button = FindWindowExW(shelf.window(), nullptr, L"BUTTON", L"Copy");
        require(list && ListView_GetItemCount(list) == 2 && button, "Locate the recent images and copy command");
        ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SendMessageW(button, BM_CLICK, 0, 0);
        require(IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)) &&
                !IsClipboardFormatAvailable(CF_UNICODETEXT), "Shelf copy offers a virtual PNG to Explorer");
    }
    require(history.clear(), "Clear history after closing the shelf");
    const auto original = paste_image(host);
    require(original.bounds() == input.bounds() && std::ranges::equal(original.pixels(), input.pixels()),
            "A delayed shelf copy survives closing the shelf and deleting the original history record");
    std::cout << "History preview and shelf offer full-size images and virtual PNG files\n";
}

} // namespace

void verify_pin_view_desktop();
void verify_capture_startup_desktop();

int wmain(int argc, wchar_t** argv) {
    if (argc == 3) {
        const auto command = std::wstring(argv[1]) + L" " + argv[2];
        if (const auto exit_code = run_capture_worker(command)) return *exit_code;
        return run_ocr_worker(command).value_or(2);
    }
    enable_ocr_worker();
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        require(SUCCEEDED(OleInitialize(nullptr)), "Initialize OLE");
        struct Ole { ~Ole() { OleUninitialize(); } } ole;
        const auto before = screen_cursor();
        struct CursorRestore { Point p; ~CursorRestore() { SetCursorPos(p.x, p.y); } } cursor_restore{before};
        if (argc == 2 && std::wstring_view(argv[1]) == L"--capture-startup") {
            verify_capture_startup_desktop();
            return 0;
        }
        if (argc == 2 && std::wstring_view(argv[1]) == L"--pin-view") {
            verify_pin_view_desktop();
            return 0;
        }
        struct ClipboardRestore {
            ComPtr<IDataObject> previous;
            ~ClipboardRestore() { if (previous) OleSetClipboard(previous.Get()); }
        } clipboard_restore;
        const bool close_only = argc == 2 && std::wstring_view(argv[1]) == L"--pin-close";
        if (!close_only) OleGetClipboard(&clipboard_restore.previous);
        Graphics graphics;
        require(graphics.open(), "Open fixture renderer");
        Image blank(440, 240, 0xffffffffu);
        Document page;
        for (int i = 0; i < 2; ++i) {
            Mark mark;
            mark.tool = Tool::Text;
            mark.text = i ? L"SECOND ROW" : L"FIRST WORD";
            mark.size = 46;
            mark.color = 0xff161616u;
            mark.from = mark.to = {25, 30 + i * 84};
            page.push(std::move(mark));
        }
        const auto image = render_export(graphics, blank, blank.bounds(), page);
        const auto ocr = std::async(std::launch::async, [&] { return recognize_image_words(image); }).get();
        if (ocr.status == OcrStatus::Unavailable) return 77;
        require(ocr.status == OcrStatus::Complete && ocr.lines.size() == 2 && ocr.lines[0].words.size() == 2 &&
                ocr.lines[1].words.size() == 2, "Recognize fixture source words");
        const auto host = CreateWindowExW(0, L"Static", L"WSnip desktop fixture", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            40, 40, 700, 530, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(host != nullptr, "Open fixture owner");
        struct Window { HWND hwnd; ~Window() { DestroyWindow(hwnd); } } owner{host};
        Preferences prefs;
        prefs.language = Language::English;
        prefs.ocr_language = OcrLanguage::Profile;
        if (close_only) {
            pin_close_round(host, image, ocr, prefs);
            return 0;
        }
        pin_glow_round(host, graphics, prefs);
        pin_round(host, image, ocr, prefs, false);
        pin_round(host, image, ocr, prefs, true);
        pin_close_round(host, image, ocr, prefs);
        history_round(host, image, ocr, prefs);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
