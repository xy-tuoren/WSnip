#include "win/clip_reader.hpp"
#include "win/recording_session.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <oleacc.h>
#include <cstdio>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }

// Two periodic axes with different periods make a one-pixel error visible at any edge.
uint32_t pixel(int x, int y) {
    return 0xff000000u | (x % 31 < 12 ? 0x990000 : 0x220000) | (y % 17 < 5 ? 0xcc00 : 0x4400) | 0x33u;
}

bool matches_pattern(const Image& image, Rect region, Point origin) {
    if (image.width() != region.width() || image.height() != region.height()) return false;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.row(y)[x] != pixel(region.left - origin.x + x, region.top - origin.y + y)) return false;
        }
    }
    return true;
}

// The last physical pixel changes during pause. Repaint it whenever the
// fixture is exposed, including when the recording controls change state.
struct Marker { Point at; uint32_t color; };
std::optional<Marker> marker;

LRESULT CALLBACK pattern(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg != WM_PAINT) return DefWindowProcW(window, msg, wp, lp);
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    for (int y = 0; y < client.bottom; y += 17) {
        for (int x = 0; x < client.right; x += 31) {
            for (int dy : {0,5}) for (int dx : {0,12}) {
                const auto value = pixel(x + dx, y + dy);
                SetDCBrushColor(dc, RGB((value >> 16) & 255, (value >> 8) & 255, value & 255));
                RECT cell{x + dx, y + dy, x + (dx ? 31 : 12), y + (dy ? 17 : 5)};
                FillRect(dc, &cell, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
        }
    }
    if (marker) {
        const auto color = marker->color;
        SetPixelV(dc, marker->at.x, marker->at.y, RGB((color >> 16) & 255, (color >> 8) & 255, color & 255));
    }
    EndPaint(window, &paint);
    return 0;
}

void pump(RecordingSession& session) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (session.route(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool until(RecordingSession& session, auto predicate, int timeout = 4500) {
    const auto deadline = GetTickCount64() + timeout;
    do {
        pump(session);
        if (predicate()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    return false;
}

std::wstring caption(HWND window) {
    wchar_t text[160]{};
    GetWindowTextW(window, text, static_cast<int>(std::size(text)));
    return text;
}

std::wstring accessible_name(HWND window) {
    ComPtr<IAccessible> acc;
    if (FAILED(AccessibleObjectFromWindow(window, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
                                          reinterpret_cast<void**>(acc.GetAddressOf())))) return {};
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR value{};
    acc->get_accName(self, &value);
    std::wstring result = value ? value : L"";
    SysFreeString(value);
    return result;
}

void key(RecordingSession& session, WORD vk, bool shift = false) {
    std::array<INPUT, 4> sequence{};
    UINT count{};
    const auto append = [&](WORD code, bool up) {
        auto& event = sequence[count++];
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = code;
        event.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    };
    if (shift) append(VK_SHIFT, false);
    append(vk, false);
    append(vk, true);
    if (shift) append(VK_SHIFT, true);
    check(SendInput(count, sequence.data(), sizeof(INPUT)) == count, "Send native keyboard input");
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_INPUT);
    pump(session);
}

void drag(RecordingSession& session, Point start, Point end, HWND editor) {
    check(SetCursorPos(start.x, start.y) != FALSE, "Place cursor on the recording area");
    check(until(session, [&] { return WindowFromPoint({start.x, start.y}) == editor; }), "Editor receives input over the selection and grips");
    INPUT click{};
    click.type = INPUT_MOUSE;
    click.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    check(SendInput(1, &click, sizeof(click)) && until(session, [&] { return GetCapture() == editor; }), "Grab the recording area");
    check(SetCursorPos(end.x, end.y) != FALSE, "Move to the adjustment destination");
    click.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    check(SendInput(1, &click, sizeof(click)) && until(session, [&] { return GetCapture() != editor; }), "Release the recording area");
}

void run(HWND host, Point origin, bool record, const std::filesystem::path& staging) {
    const Rect initial{origin.x + 60, origin.y + 85, origin.x + 320, origin.y + 252};
    if (record) {
        DwmFlush();
        check(matches_pattern(capture_screen(initial), initial, origin), "Synthetic backdrop must be visible before recording");
    }
    Preferences prefs;
    prefs.language = record ? Language::English : Language::Chinese;
    prefs.recording_format = RecordingFormat::Mp4;
    prefs.recording_cursor = false;
    RecordingSession session(host, initial, prefs, staging, [](RecordingFormat) { return true; });
    check(session.open(), "Open the native recording session");
    const auto panel = session.window();
    session.focus_controls();
    const auto adjust = FindWindowExW(panel, nullptr, L"Button", prefs.label(L"微调范围", L"Adjust area"));
    const auto start = FindWindowExW(panel, nullptr, L"Button", prefs.label(L"录制", L"Record"));
    check(adjust && start && accessible_name(adjust) == caption(adjust), "Read the localized Adjust area action via MSAA");
    check(GetNextDlgTabItem(panel, start, TRUE) == adjust, "Adjust precedes Record in keyboard traversal");
    const auto choose = [&](int id, int row) {
        const auto combo = GetDlgItem(panel, id);
        SendMessageW(combo, CB_SETCURSEL, row, 0);
        SendMessageW(panel, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
    };
    choose(331, 2); choose(332, 1); choose(333, 2);
    if (record) SendMessageW(start, BM_CLICK, 0, 0);
    SendMessageW(adjust, BM_CLICK, 0, 0);
    const auto editor = FindWindowW(L"WSnip.RecordingArea", prefs.label(L"录屏范围", L"Recording area"));
    check(editor && IsWindowVisible(editor) && GetFocus() == start, "Enter adjustment with keyboard focus on Record");
    check(SendDlgItemMessageW(panel, 331, CB_GETCURSEL, 0, 0) == 2 && SendDlgItemMessageW(panel, 332, CB_GETCURSEL, 0, 0) == 1 &&
          SendDlgItemMessageW(panel, 333, CB_GETCURSEL, 0, 0) == 2, "Retain quality, frame rate and microphone before recording");
    if (!record) {
        key(session, VK_TAB, true);
        check(GetFocus() == adjust && accessible_name(adjust) == L"完成微调", "Shift+Tab reaches the localized Done adjusting action");
        key(session, VK_RETURN);
        check(until(session, [&] { return !IsWindow(editor) && IsWindowVisible(panel) && GetFocus() == start; }), "Done adjusting returns to configuration");
        SendMessageW(adjust, BM_CLICK, 0, 0);
        const auto reopened = FindWindowW(L"WSnip.RecordingArea", L"录屏范围");
        check(reopened && GetFocus() == start, "Reopen the recording editor");
        key(session, VK_ESCAPE);
        check(until(session, [&] { return !IsWindowVisible(panel) && !IsWindow(reopened); }) && session.temporary().empty(), "Cancel adjustment before opening a file");
        return;
    }
    const auto before = GetTickCount64();
    check(until(session, [&] { return GetTickCount64() - before >= 3150; }) && IsWindowVisible(editor) && session.temporary().empty(),
          "The interrupted countdown cannot start an encoder");
    choose(330, 1); // GIF disables the selected microphone. No real audio is captured.
    check(!IsWindowEnabled(GetDlgItem(panel, 333)), "Editing the format updates the audio controls");
    auto expected = initial.offset(19, 11);
    const auto center = handle_point(initial, Handle::None);
    drag(session, center, {center.x + 19, center.y + 11}, editor);
    const auto se = handle_point(expected, Handle::SE);
    drag(session, {se.x - 2, se.y - 2}, {se.x + 35, se.y + 17}, editor);
    expected.right += 37; expected.bottom += 19;
    key(session, VK_RIGHT);
    key(session, VK_DOWN, true);
    expected = expected.offset(1, 0); ++expected.bottom;
    const auto size = std::to_wstring(expected.width()) + L" × " + std::to_wstring(expected.height()) + L" px";
    check(until(session, [&] { return FindWindowExW(panel, nullptr, L"Static", size.c_str()); }), "Announce the physical dimensions after mouse and keyboard edits");
    key(session, VK_RETURN);
    check(until(session, [&] { return !IsWindow(editor) && caption(start) == L"Start now" && GetFocus() == start; }), "Discard adjustment overlay before the fresh countdown");
    check(until(session, [&] { return caption(start) == L"Pause"; }, 8000), "Fresh countdown reaches the real capture worker");
    const auto hold = [&](DWORD ms) {
        const auto begin = GetTickCount64();
        check(until(session, [&] { return GetTickCount64() - begin >= ms; }), "Allow the recording worker to sample");
    };
    hold(400);
    SendMessageW(start, BM_CLICK, 0, 0);
    check(until(session, [&] { return caption(start) == L"Resume"; }), "Pause the static recording");
    const Point corner{expected.right - origin.x - 1, expected.bottom - origin.y - 1};
    const auto update = [&](uint32_t color) {
        marker = Marker{corner, color};
        check(RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW), "Update one pixel of the backdrop");
        DwmFlush();
    };
    update(0xff0080ff); // This intermediate color must never be encoded.
    hold(240);
    update(pixel(corner.x, corner.y) ^ 1);
    SendMessageW(start, BM_CLICK, 0, 0);
    check(until(session, [&] { return caption(start) == L"Pause"; }), "Resume after changing one bit");
    hold(600);
    const auto finish = FindWindowExW(panel, nullptr, L"Button", L"Save…");
    check(finish && IsWindowVisible(finish), "Find the recording finish action");
    SendMessageW(finish, BM_CLICK, 0, 0);
    check(until(session, [&] { return !IsWindowVisible(panel); }) && session.status() == S_OK, "Finish the adjusted recording");
    Image frame;
    check(SUCCEEDED(read_clip_frame(session.temporary(), RecordingFormat::Gif, 0, frame)) &&
          frame.width() == expected.width() && frame.height() == expected.height(), "Decode a GIF with the adjusted dimensions");
    check(matches_pattern(frame, expected, origin), "Every exported pixel matches its final screen coordinates");
    GifClipReader decoded;
    check(SUCCEEDED(decoded.open(session.temporary())) && decoded.count() == 2 && decoded.frame(1),
          "Keep only the initial frame and the one-pixel change after resume");
    frame.pixels().back() ^= 1;
    check(std::ranges::equal(decoded.image().pixels(), frame.pixels()),
          "The resumed frame preserves every other pixel and never shows the paused color");
    std::puts("Paused GIF: two frames, one changed bit, no intermediate paused frame");
    std::printf("Decoded %d x %d GIF, %d pixels match their adjusted screen coordinates\n", frame.width(), frame.height(), frame.width()*frame.height());
}
} // namespace

int main() {
    if (!GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0)) return 77;
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        check(SUCCEEDED(OleInitialize(nullptr)), "Initialize desktop COM");
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        const auto work = work_area(screen_cursor());
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = pattern;
        cls.lpszClassName = L"WSnip.Test.RecordingPattern";
        check(RegisterClassW(&cls) != 0, "Register synthetic backdrop");
        // Keep other applications below the pattern while the recording controls have focus.
        const auto host = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"WSnip recording test", WS_POPUP | WS_VISIBLE,
            work.left + 20, work.top + 25, 480, 330, nullptr, nullptr, cls.hInstance, nullptr);
        check(host != nullptr, "Open the synthetic backdrop");
        SetForegroundWindow(host); UpdateWindow(host); DwmFlush();
        POINT client{};
        check(ClientToScreen(host, &client) != FALSE, "Locate the pattern in physical screen pixels");
        const Point origin{client.x, client.y};
        const auto staging = std::filesystem::temp_directory_path() / (L"WSnip-area-test-" + std::to_wstring(GetCurrentProcessId()));
        run(host, origin, false, staging);
        run(host, origin, true, staging);
        check(!std::filesystem::exists(staging.wstring() + L".gif"), "Remove the test recording on session teardown");
        DestroyWindow(host); OleUninitialize();
        std::puts("WSnip recording area desktop tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s (Win32 %lu)\n", error.what(), GetLastError());
        return 1;
    }
}
