#include "core/geometry.hpp"
#include "win/desktop_duplication.hpp"
#include "win/ocr_worker.hpp"
#include "win/annotation_view.hpp"
#include "win/ocr_engine.hpp"
#include "win/history_preview.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/pin.hpp"
#include <dwmapi.h>
#include <cmath>
#include <cstdio>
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

void mouse(DWORD event) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = event;
    require(SendInput(1, &input, sizeof(input)) == 1, "SendInput mouse");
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

DWORD last_clipboard_open_error{}, last_clipboard_read_error{};

std::wstring clipboard() {
    std::wstring text;
    last_clipboard_open_error = last_clipboard_read_error = ERROR_SUCCESS;
    const auto deadline = GetTickCount64() + 750;
    while (!OpenClipboard(nullptr)) {
        last_clipboard_open_error = GetLastError();
        if (last_clipboard_open_error != ERROR_ACCESS_DENIED || GetTickCount64() >= deadline) return text;
        pump(15);
    }
    last_clipboard_open_error = ERROR_SUCCESS;
    const auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data) last_clipboard_read_error = GetLastError();
    if (const auto bytes = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr) {
        text = bytes;
        GlobalUnlock(data);
    }
    CloseClipboard();
    return text;
}

std::wstring acc_value(HWND pin, bool name = false) {
    ComPtr<IAccessible> provider;
    if (FAILED(AccessibleObjectFromWindow(pin, OBJID_CLIENT, IID_IAccessible,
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

COLORREF composited_pixel(Point p) {
    DwmFlush();
    ScreenGrabber grabber({p.x, p.y, p.x + 1, p.y + 1});
    require(grabber.sample(), "Sample the composited desktop");
    const uint32_t value = grabber.image().row(0)[0];
    return RGB(value >> 16, value >> 8, value);
}

template<class Predicate>
COLORREF await_composited_pixel(Point point, Predicate matches, const char* failure) {
    // A hosted desktop can take several presentation frames to expose a new layered window.
    const auto deadline = GetTickCount64() + 1200;
    do {
        const auto pixel = composited_pixel(point);
        if (matches(pixel)) return pixel;
        pump(20);
    } while (GetTickCount64() < deadline);
    throw std::runtime_error(failure);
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
    const auto backdrop = composited_pixel(near_left);
    const auto near_target = window_at(near_left);
    const auto far_target = window_at(far_left);
    const auto corner_target = window_at({place.left, place.top});
    const auto center_target = window_at(center(place));
    require(pin.open(place), "Open rounded pin with glow");
    pump(80);
    RECT frame{};
    GetWindowRect(pin.window(), &frame);
    require(rect(frame) == place, "Glow leaves the pin's original pixel rectangle unchanged");
    const auto idle = await_composited_pixel(near_left, [&](COLORREF pixel) { return pixel != backdrop; },
                                             "Idle glow is visible just outside the image");
    require(hit_band(near_left), "The outer four DIP take resize input");
    require(window_at(far_left) == far_target, "The glow beyond the resize band stays click-through");
    require(window_at({place.left, place.top}) == corner_target, "A transparent corner outside the round grip stays click-through");
    const auto interior = center(place);
    constexpr auto burgundy = RGB(145, 70, 48);
    await_composited_pixel(interior, [=](COLORREF pixel) { return pixel == burgundy; },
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
    const auto resize_cursor = LoadCursorW(nullptr, IDC_SIZEWE);
    const auto cursor_matches = [resize_cursor] {
        CURSORINFO cursor{sizeof(CURSORINFO)};
        return GetCursorInfo(&cursor) && cursor.hCursor == resize_cursor;
    };
    const auto before = cursor_matches();
    POINT position{};
    require(GetCursorPos(&position) && position.x == near_left.x && position.y == near_left.y && hit_band(near_left),
            "The desktop pointer reaches the exterior grip");
    const auto handled = SendMessageW(grip, WM_SETCURSOR, reinterpret_cast<WPARAM>(grip), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    std::printf("Grip cursor matches: global before=%d, global after=%d, thread after=%d, handled=%lld\n",
                before, cursor_matches(), GetCursor() == resize_cursor, static_cast<long long>(handled));
    require(handled == TRUE && GetCursor() == resize_cursor, "Exterior edge sets a resize cursor");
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
    const auto active = await_composited_pixel(near_left, [&](COLORREF pixel) {
        return pixel != idle && (high_contrast() || GetBValue(pixel) > GetRValue(pixel));
    }, "Hover changes the idle edge to blue");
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
    await_composited_pixel(near_left, [&](COLORREF pixel) {
        return high_contrast() ? pixel != backdrop : pixel != active && GetBValue(pixel) > GetRValue(pixel);
    }, "Click-through mode keeps a softer blue outline");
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
    const auto hidden_backdrop = composited_pixel(far_left);
    pin.set_passthrough(false);
    prefs.pin_glow_percent = 0;
    move({94, 125});
    pin.reload_glow_preference();
    pin.show(true);
    pump(60);
    require(composited_pixel(far_left) == hidden_backdrop, "A zero-strength preference suppresses idle glow");
    require(hit_band(near_left), "Zero idle glow keeps the exterior resize band available");
    Pin above(host, Image(88, 96, 0xff186048u), prefs);
    require(above.open({153, 210, 241, 306}), "Open a second pin overlapping the first pin's edge");
    constexpr auto green = RGB(24, 96, 72);
    const Rect stack_sample{near_left.x - 8, near_left.y - 8, near_left.x + 8, near_left.y + 8};
    DesktopDuplication duplication;
    bool checked_duplication = false, duplication_ready = false;
    const auto await_front_pixel = [&](const char* failure) {
        Image frame;
        const auto deadline = GetTickCount64() + 1500;
        COLORREF gdi = CLR_INVALID, dxgi = CLR_INVALID;
        do {
            gdi = composited_pixel(near_left);
            if (gdi == green) return;
            if (!checked_duplication) {
                checked_duplication = true;
                duplication_ready = duplication.open(stack_sample);
            }
            if (duplication_ready && duplication.read(frame, true) != DesktopDuplication::State::Unavailable && !frame.empty()) {
                const uint32_t pixel = frame.row(8)[8];
                dxgi = RGB(pixel >> 16, pixel >> 8, pixel);
                if (dxgi == green) return;
            }
            pump(20);
        } while (GetTickCount64() < deadline);
        RECT front{};
        GetWindowRect(above.window(), &front);
        DWORD cloaked = 0;
        DwmGetWindowAttribute(above.window(), DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        const auto solo = composited_pixel({near_left.x - 18, near_left.y});
        std::printf("Stacking sample: GDI=%08lx DXGI=%08lx solo=%08lx front_hit=%d rear_grip_hit=%d cloaked=%lu bounds=%ld,%ld,%ld,%ld\n",
                    gdi, dxgi, solo, window_at(near_left) == above.window(), hit_band(near_left),
                    cloaked, front.left, front.top, front.right, front.bottom);
        throw std::runtime_error(failure);
    };
    UpdateWindow(above.window());
    await_front_pixel("The newer pin is above the first one's edge");
    move(center(place));
    await_front_pixel("The first pin's hover glow stays below the pin in front");
    require(window_at(near_left) == above.window(), "A rear pin's resize band leaves the pin in front reachable");
    require(composited_pixel({place.right, center(place).y}) != composited_pixel({place.right + 16, center(place).y}),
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
    bool composed_cursor{}, thread_cursor{};
    while (GetTickCount64() < limit && !thread_cursor) {
        pump(30);
        CURSORINFO cursor{sizeof(CURSORINFO)};
        composed_cursor = GetCursorInfo(&cursor) && cursor.hCursor == text_cursor;
        POINT position{};
        require(GetCursorPos(&position) && position.x == hover.x && position.y == hover.y && WindowFromPoint(position) == pin.window(),
                "The desktop pointer is on a pin word");
        const auto handled = SendMessageW(pin.window(), WM_SETCURSOR, reinterpret_cast<WPARAM>(pin.window()),
                                          MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        thread_cursor = handled == TRUE && GetCursor() == text_cursor;
    }
    std::printf("Text cursor: global=%d thread=%d layered=%d focus_preserved=%d\n",
                composed_cursor, thread_cursor, transparent, GetForegroundWindow() == host);
    require(thread_cursor && GetForegroundWindow() == host, "On-demand OCR hover reaches the text cursor without moving focus");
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
    const auto after = composited_pixel(hover);
    require(before != after, "Selection highlight must cover the displayed word");
    const auto selected = acc_value(pin.window());
    const auto sequence_before = GetClipboardSequenceNumber();
    copy();
    const auto copied = clipboard();
    if (copied != L"WORD\r\nSECOND") {
        std::printf("Range copy: layered=%d selection_exact=%d selection_length=%zu copied_length=%zu "
                    "open_error=%lu read_error=%lu clipboard_changed=%d pin_owns_clipboard=%d pin_focused=%d\n",
                    transparent, selected == L"WORD\r\nSECOND", selected.size(), copied.size(),
                    last_clipboard_open_error, last_clipboard_read_error, sequence_before != GetClipboardSequenceNumber(),
                    GetClipboardOwner() == pin.window(), GetForegroundWindow() == pin.window() && GetFocus() == pin.window());
    }
    require(copied == L"WORD\r\nSECOND", "Mouse selects just the requested range across lines");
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
        for (;;) {
            POINT pointer{};
            const auto text_cursor = LoadCursorW(nullptr, IDC_IBEAM);
            if (GetCursorPos(&pointer) && pointer.x == word.x && pointer.y == word.y && WindowFromPoint(pointer) == pin.window() &&
                SendMessageW(pin.window(), WM_SETCURSOR, reinterpret_cast<WPARAM>(pin.window()),
                             MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)) == TRUE && GetCursor() == text_cursor) break;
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
        click();
        require(IsWindowVisible(pin.window()), "The first stationary click after a drag keeps the pin open");
        mouse(MOUSEEVENTF_LEFTDOWN);
        require(IsWindowVisible(pin.window()), "The second down keeps the pin open until release");
        mouse(MOUSEEVENTF_LEFTUP);
        require(!IsWindowVisible(pin.window()), "Two clean clicks close the pin after OCR is ready");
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
        key('R', true);
        key('R', false);
        require(pin.image().width() == input.height() && pin.image().height() == input.width(), "R rotates the focused pin");
        key(VK_ESCAPE, true);
        key(VK_ESCAPE, false);
        require(!IsWindowVisible(pin.window()), "Esc closes a focused pin with no text selection");
    }
    std::cout << "Pin close passes text guards, drag cancellation, Alt override and keyboard focus\n";
}

void history_round(HWND host, const Image& input, const OcrResult& ocr, const Preferences& prefs) {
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
    require(history.record_copy(input), "Store fixture screenshot");
    HistoryPreview dialog(host, history, prefs, {});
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
    bool text_hit{};
    while (GetTickCount64() < limit && !text_hit) {
        pump(30);
        POINT pointer{};
        require(GetCursorPos(&pointer) && pointer.x == word.x && pointer.y == word.y &&
                WindowFromPoint(pointer) == dialog.window(), "Desktop pointer reaches the fitted preview word");
        text_hit = SendMessageW(dialog.window(), WM_SETCURSOR, reinterpret_cast<WPARAM>(dialog.window()),
                                MAKELPARAM(HTCLIENT, WM_MOUSEMOVE)) == TRUE && GetCursor() == text_cursor;
    }
    require(text_hit, "Fitted preview word uses an I-beam");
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
    require(IsClipboardFormatAvailable(CF_DIBV5) && !IsClipboardFormatAvailable(CF_UNICODETEXT),
            "Changing history entries discards words and copies the new image");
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
}

} // namespace

void verify_pin_view_desktop();

int wmain(int argc, wchar_t** argv) {
    if (argc == 3) return run_ocr_worker(std::wstring(argv[1]) + L" " + argv[2]).value_or(2);
    enable_ocr_worker();
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        require(SUCCEEDED(OleInitialize(nullptr)), "Initialize OLE");
        struct Ole { ~Ole() { OleUninitialize(); } } ole;
        const auto before = screen_cursor();
        struct CursorRestore { Point p; ~CursorRestore() { SetCursorPos(p.x, p.y); } } cursor_restore{before};
        if (argc == 2 && std::wstring_view(argv[1]) == L"--pin-view") {
            verify_pin_view_desktop();
            return 0;
        }
        struct ClipboardRestore {
            ComPtr<IDataObject> previous;
            ~ClipboardRestore() { if (previous) OleSetClipboard(previous.Get()); }
        } clipboard_restore;
        OleGetClipboard(&clipboard_restore.previous);
        Graphics graphics;
        require(graphics.open(), "Open fixture renderer");
        const auto mode = argc == 2 ? std::wstring_view(argv[1]) : std::wstring_view{};
        const auto host = CreateWindowExW(0, L"Static", L"WSnip desktop fixture", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            40, 40, 700, 530, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        require(host != nullptr, "Open fixture owner");
        struct Window { HWND hwnd; ~Window() { DestroyWindow(hwnd); } } owner{host};
        Preferences prefs;
        prefs.language = Language::English;
        prefs.ocr_language = OcrLanguage::Profile;
        if (mode == L"--pin-glow") {
            pin_glow_round(host, graphics, prefs);
            return 0;
        }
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
        if (mode.empty()) pin_glow_round(host, graphics, prefs);
        if (mode != L"--history-text") {
            pin_round(host, image, ocr, prefs, false);
            pin_round(host, image, ocr, prefs, true);
            pin_close_round(host, image, ocr, prefs);
        }
        if (mode != L"--pin-text") history_round(host, image, ocr, prefs);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
