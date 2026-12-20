#include "win/overlay.hpp"
#include "win/screen.hpp"

#include <algorithm>
#include <cstdio>
#include <dwmapi.h>
#include <future>
#include <stdexcept>
#include <string_view>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void require(bool ok, const char* detail) {
    if (!ok) throw std::runtime_error(detail);
}

constexpr auto fixture_class = L"WSnip.CaptureSource";
struct Panel {
    HWND window{};
    COLORREF color{};
    unsigned paints{};

    Panel(Rect area, COLORREF fill, bool layered, HWND parent = nullptr) : color(fill) {
        const DWORD style = parent ? 0 : WS_EX_TOPMOST | WS_EX_TOOLWINDOW | (layered ? WS_EX_LAYERED : 0);
        window = CreateWindowExW(style, fixture_class, L"", parent ? WS_CHILD : WS_POPUP,
                                 area.left, area.top, area.width(), area.height(), parent, nullptr, GetModuleHandleW(nullptr), this);
        require(window != nullptr, "Create the capture source");
        if (layered) require(SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA), "Make the floating panel opaque");
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
    }
    ~Panel() { DestroyWindow(window); }

    void change() {
        const auto previous = paints;
        color ^= 0x00ffffff;
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        require(paints > previous, "Repaint the source underneath the frozen overlay");
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* panel = reinterpret_cast<Panel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message != WM_PAINT || !panel) return DefWindowProcW(hwnd, message, wp, lp);
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        SetDCBrushColor(dc, panel->color);
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(hwnd, &paint);
        ++panel->paints;
        return 0;
    }
};

void drain() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    DwmFlush();
}

void verify_detached_frame(Rect crop) {
    ScreenGrabber invalid({});
    require(!invalid.sample() && std::move(invalid).take_image().empty(), "An unsampled DIB cannot produce an image");
    const auto take = [crop] {
        ScreenGrabber grabber(crop);
        require(grabber.sample(), "Capture an odd-width desktop section");
        const auto data = grabber.bgrx().data();
        auto reference = grabber.image();
        auto adopted = std::move(grabber).take_image();
        require(adopted.pixels().data() == data && !grabber.ready() && !grabber.sample() &&
                grabber.bgrx().empty() && std::move(grabber).take_image().empty(),
                "The image takes sole ownership of the original DIB pixels");
        return std::pair{std::move(reference), std::move(adopted)};
    };

    // The overlay joins its reader before painting. Release the last
    // reference on the UI thread or on a background writer after it exits.
    DWORD baseline{};
    for (int pass = 0; pass < 8; ++pass) {
        auto [reference, image] = std::async(std::launch::async, take).get();
        require(image.bounds() == reference.bounds() && std::ranges::equal(image.pixels(), reference.pixels()) &&
                std::ranges::all_of(image.pixels(), [](uint32_t pixel) { return (pixel >> 24) == 255; }),
                "Detached pixels match the independent opaque copy after reader exit");
        const DWORD held = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        Image copy = image;
        image.row(0)[0] ^= 0xffffffu;
        if (pass % 2)
            std::async(std::launch::async, [last = std::move(image)]() mutable { last = {}; }).get();
        else image = {};
        require(copy.row(0)[0] == reference.row(0)[0], "A deep copy survives releasing its native bitmap");
        const DWORD objects = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        if (!pass) baseline = objects;
        if (held != objects + 1 || objects != baseline)
            std::printf("Detached DIB round %d, held %lu, released %lu, baseline %lu\n", pass, held, objects, baseline);
        require(held == objects + 1 && objects == baseline, "Close every detached bitmap after use");
    }
    std::printf("8 detached DIB captures, %d x %d, exact after reader exit, GDI %lu -> %lu\n",
                crop.width(), crop.height(), baseline, GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
}

void drag(HWND window, Rect crop, bool delayed) {
    const auto location = [window](int x, int y) {
        POINT p{x, y};
        require(ScreenToClient(window, &p), "Map a physical pixel to the selection window");
        return MAKELPARAM(p.x, p.y);
    };
    const auto start = location(crop.left, crop.top), end = location(crop.right, crop.bottom);
    require(SetCursorPos(crop.left + (delayed ? 12 : 0), crop.top), "Place the pointer for the queued press");
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, start);
    require(SetCursorPos(crop.right, crop.bottom + (delayed ? 9 : 0)), "Move the pointer past a queued release");
    SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, end);
    SendMessageW(window, WM_LBUTTONUP, 0, end);
    SendMessageW(window, WM_KEYDOWN, VK_RETURN, 1);
}
} // namespace

void verify_capture_startup_desktop() {
    WNDCLASSW klass{};
    klass.lpfnWndProc = Panel::dispatch;
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.lpszClassName = fixture_class;
    require(RegisterClassW(&klass), "Register the capture source");
    const auto work = work_area(screen_cursor());
    require(work.width() >= 560 && work.height() >= 360, "Fit the screenshot fixture on the display");
    const auto screen = Rect{0, 0, 520, 320}.offset(work.left + (work.width() - 520) / 2, work.top + (work.height() - 320) / 2);
    const auto crop = Rect{53, 47, 446, 264}.offset(screen.left, screen.top);
    Panel source(screen, RGB(42, 133, 189), false);
    Panel floating(Rect{155, 86, 316, 197}.offset(screen.left, screen.top), RGB(203, 131, 16), true);
    Preferences prefs;
    prefs.auto_snap_mode = AutoSnapMode::Off;
    {
        Overlay empty(source.window, {}, {}, prefs, true);
        require(empty.open_capture() == Overlay::CaptureResult::NoImage && !empty.window(),
                "An empty desktop must not show a blank capture window");
    }

    drain();
    verify_detached_frame(crop);
    DWORD gdi{}, user{};
    for (int i = 0; i < 12; ++i) {
        drain();
        prefs.language = i % 2 ? Language::English : Language::Chinese;
        HWND handle{};
        {
            const auto expected = capture_screen(crop);
            require(!expected.empty() && expected.row(6)[6] != expected.row(98)[192],
                    "The composed reference must include both the background and the floating panel");
            Overlay overlay(source.window, screen, capture_candidates(screen), prefs, true);
            require(overlay.open_capture() == Overlay::CaptureResult::Ready, "Open a real desktop selection");
            handle = overlay.window();
            wchar_t title[96]{};
            GetWindowTextW(handle, title, static_cast<int>(std::size(title)));
            require(IsWindowVisible(handle) && std::wstring_view(title) ==
                        prefs.label(L"WSnip 截图选区", L"WSnip screenshot selection"), "Show the localized selection");
            source.change();
            floating.change();
            drain();
            if (i % 3 == 2) {
                SendMessageW(handle, WM_CLOSE, 0, 0);
                require(!overlay.take_result(), "Cancelling a capture must not export a frame");
            } else {
                drag(handle, crop, i % 4 >= 2);
                auto result = overlay.take_result();
                require(result && result->action == Output::Pin && result->region == crop, "Export the original physical region");
                require(result->image.bounds() == expected.bounds() && std::ranges::equal(result->image.pixels(), expected.pixels()),
                        "The selection must retain every frozen pixel, including the floating panel");
            }
            require(!IsWindowVisible(handle) && !GetCapture(), "Dismiss the overlay and release mouse capture");
        }
        require(!IsWindow(handle), "Destroy the selection window after closing it");
        drain();
        if (i == 3) {
            gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
            user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        }
    }
    const auto final_gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const auto final_user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    std::printf("12 capture sessions, 8 frozen 393 x 217 crops, 4 cancelled, GDI %lu -> %lu, USER %lu -> %lu\n",
                gdi, final_gdi, user, final_user);
    require(gdi && user && final_gdi <= gdi + 2 && final_user <= user + 2, "Release per-session window and GDI resources");

    // This child blends into its parent. Only the frozen native hierarchy
    // can recover its original rectangle after it disappears.
    constexpr Rect child{48, 60, 140, 234};
    const auto bounds = child.offset(screen.left, screen.top);
    const auto point = handle_point(bounds, Handle::None);
    for (bool enabled : {true, false}) {
        Panel target(child, source.color, false, source.window);
        require(SetCursorPos(point.x, point.y), "Place the cursor over the native child");
        drain();
        prefs.auto_snap_mode = enabled ? AutoSnapMode::WindowsAndControls : AutoSnapMode::Off;
        Overlay overlay(source.window, screen, capture_candidates(screen), prefs, true);
        require(overlay.open_capture() == Overlay::CaptureResult::Ready, "Freeze the native control hierarchy");
        ShowWindow(target.window, SW_HIDE);
        const auto handle = overlay.window();
        if (!enabled) SendMessageW(handle, WM_KEYDOWN, prefs.canvas_keys[canvas_index(CanvasAction::ToggleSnap)], 1);
        drag(handle, {point.x, point.y, point.x, point.y}, false);
        const auto result = overlay.take_result();
        require(result && result->action == Output::Pin && result->region == bounds &&
                    prefs.auto_snap_mode == (enabled ? AutoSnapMode::WindowsAndControls : AutoSnapMode::Off),
                "Snap to the original child in physical desktop coordinates, including after a temporary toggle");
    }
    std::printf("Frozen native child selected twice, including after turning snap on during capture\n");
}
