// A real portable, an ephemeral hosted Windows profile and a private test desktop.
// This test deliberately exercises clipboard interoperability across processes.
#include <windows.h>
#include <dwmapi.h>
#include "environment.hpp"
#include "menu_input.hpp"
#include "../../src/win/messages.hpp"
#include "../../src/win/settings_control_ids.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr auto tray = L"WSnip.TrayHost";
constexpr auto selection = L"WSnip.Selection";
constexpr auto pin = L"WSnip.Pin";
constexpr int width = 600, height = 316;
COLORREF background = RGB(32, 98, 182);

void check(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}

bool hosted_fixture() {
    wchar_t value[128]{};
    DWORD bytes{};
    return desktop_test::hosted() &&
           GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, value, sizeof(value), &bytes) &&
           std::wstring_view(value).starts_with(L"WSnipTest-");
}

template<class Condition>
void wait_for(Condition ready, const char* error, DWORD limit = 5000) {
    const auto deadline = GetTickCount64() + limit;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (ready()) return;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    throw std::runtime_error(error);
}

void send(HWND target, UINT message, WPARAM wp = 0, LPARAM lp = 0) {
    DWORD_PTR unused{};
    check(SendMessageTimeoutW(target, message, wp, lp, SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &unused) != 0,
          "Application stopped responding");
}

LRESULT CALLBACK paint_source(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message != WM_PAINT) return DefWindowProcW(window, message, wp, lp);
    PAINTSTRUCT paint{};
    const auto dc = BeginPaint(window, &paint);
    SetDCBrushColor(dc, background);
    FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    const auto font = CreateFontW(-40, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto old = SelectObject(dc, font);
    TextOutW(dc, 120, 118, L"DESKTOP TOOLS", 13);
    SelectObject(dc, old);
    DeleteObject(font);
    EndPaint(window, &paint);
    return 0;
}

struct Process {
    HANDLE handle{};
    DWORD pid{};
    Process(const wchar_t* file, const wchar_t* flag) {
        auto args = L"\"" + std::wstring(file) + L"\" " + flag;
        STARTUPINFOW info{};
        info.cb = sizeof(info);
        PROCESS_INFORMATION process{};
        check(CreateProcessW(file, args.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &info, &process) != FALSE,
              "Launch the portable application");
        handle = process.hProcess;
        pid = process.dwProcessId;
        CloseHandle(process.hThread);
    }
    ~Process() { CloseHandle(handle); }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    void expect_exit() const {
        DWORD code{};
        wait_for([&] { return WaitForSingleObject(handle, 0) == WAIT_OBJECT_0; }, "Wait for portable process exit");
        check(GetExitCodeProcess(handle, &code) && !code, "Application returned a failure status");
    }
    HWND find(const wchar_t* name, bool visible = true) const {
        HWND item{};
        while ((item = FindWindowExW(nullptr, item, name, nullptr))) {
            DWORD owner{};
            GetWindowThreadProcessId(item, &owner);
            if (owner == pid && (!visible || IsWindowVisible(item))) return item;
        }
        return nullptr;
    }
    HWND shown(const wchar_t* name, bool visible = true) const {
        HWND window{};
        wait_for([&] { window = find(name, visible); return window != nullptr; }, "Expected window did not appear");
        send(window, WM_NULL);
        return window;
    }
};

void dismiss(HWND window) {
    check(PostMessageW(window, WM_CLOSE, 0, 0) != FALSE, "Dismiss the test window");
    wait_for([&] { return !IsWindowVisible(window); }, "Dismissed window is still visible");
}

void require_input_desktop() {
    BOOL active{};
    check(hosted_fixture() && GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),
          UOI_IO, &active, sizeof(active), nullptr) && active, "Input must stay on the private test desktop");
}

enum class Chord { Plain, Ctrl, CtrlAlt };

void key_press(WORD key, Chord chord = Chord::Plain) {
    require_input_desktop();
    INPUT events[6]{};
    UINT count = 0;
    const auto add = [&](WORD code, bool release = false) {
        auto& event = events[count++];
        event.type = INPUT_KEYBOARD;
        event.ki.wVk = code;
        event.ki.dwFlags = release ? KEYEVENTF_KEYUP : 0;
    };
    if (chord != Chord::Plain) add(VK_CONTROL);
    if (chord == Chord::CtrlAlt) add(VK_MENU);
    add(key);
    add(key, true);
    if (chord == Chord::CtrlAlt) add(VK_MENU, true);
    if (chord != Chord::Plain) add(VK_CONTROL, true);
    check(SendInput(count, events, sizeof(INPUT)) == count, "Deliver test keyboard input");
}

void drag_region(HWND overlay, LONG x, LONG y, int dx = width, int dy = height, bool submit_during_drag = false) {
    require_input_desktop();
    const auto thread = GetWindowThreadProcessId(overlay, nullptr);
    const auto captured = [&] {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        return GetGUIThreadInfo(thread, &info) && info.hwndCapture == overlay;
    };
    const auto button = [](DWORD flags) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = flags;
        return SendInput(1, &input, sizeof(input)) == 1;
    };
    check(SetCursorPos(x, y) && WindowFromPoint({x, y}) == overlay, "Locate the capture overlay");
    check(button(MOUSEEVENTF_LEFTDOWN), "Start dragging the test region");
    try {
        wait_for(captured, "The overlay did not take mouse capture");
        check(SetCursorPos(x + dx, y + dy), "Move to the end of the region");
        POINT end{};
        check(GetCursorPos(&end) && end.x == x + dx && end.y == y + dy, "Unexpected final cursor position");
        if (submit_during_drag) key_press(VK_RETURN);
    } catch (...) {
        button(MOUSEEVENTF_LEFTUP);
        throw;
    }
    check(button(MOUSEEVENTF_LEFTUP), "Finish dragging the test region");
    wait_for([&] { return !captured(); }, "The overlay retained mouse capture after release");
}

HWND recording_dialog(DWORD pid, bool confirm) {
    HWND dialog{};
    wait_for([&] {
        dialog = nullptr;
        while ((dialog = FindWindowExW(nullptr, dialog, L"#32770", nullptr))) {
            DWORD owner{};
            GetWindowThreadProcessId(dialog, &owner);
            if (owner != pid || !IsWindowVisible(dialog) || !IsWindowEnabled(dialog)) continue;
            if (GetDlgItem(dialog, confirm ? IDYES : IDOK) && GetDlgItem(dialog, confirm ? IDNO : IDCANCEL))
                return true;
        }
        return false;
    }, confirm ? "Show the discard confirmation" : "Show the recording Save As dialog", 12000);
    return dialog;
}

void retry_recording_save(HWND panel, DWORD pid) {
    require_input_desktop();
    const auto format = GetDlgItem(panel, 330);
    const auto audio = GetDlgItem(panel, 333);
    const auto start = GetDlgItem(panel, 481);
    const auto save = GetDlgItem(panel, 484);
    check(format && audio && start && save && IsWindowVisible(start), "Locate the recording controls");
    send(format, CB_SETCURSEL, 1);
    send(panel, WM_COMMAND, MAKEWPARAM(330, CBN_SELENDOK), reinterpret_cast<LPARAM>(format));
    check(SendMessageW(format, CB_GETCURSEL, 0, 0) == 1 && !IsWindowEnabled(audio) &&
          SendMessageW(audio, CB_GETCURSEL, 0, 0) == 0, "Limit portable recording to a silent GIF");
    send(start, BM_CLICK);
    check(!IsWindowVisible(format) && IsWindowVisible(start), "Start the portable countdown");
    send(start, BM_CLICK);
    wait_for([&] { return IsWindowVisible(save); }, "Reach the recording stage", 10000);
    RECT r{};
    check(GetWindowRect(save, &r) != FALSE, "Find the save target");
    POINT target{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
    check(SetCursorPos(target.x, target.y) && WindowFromPoint(target) == save, "Hit the live save button");
    INPUT click[4]{};
    click[0].type = click[3].type = INPUT_KEYBOARD;
    click[0].ki.wVk = click[3].ki.wVk = VK_SHIFT;
    click[3].ki.dwFlags = KEYEVENTF_KEYUP;
    click[1].type = click[2].type = INPUT_MOUSE;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    check(SendInput(4, click, sizeof(INPUT)) == 4, "Shift-click Save");
    const auto choose = [](HWND dialog, int id) {
        const auto button = GetDlgItem(dialog, id);
        check(button && PostMessageW(button, BM_CLICK, 0, 0), "Select an action in the recording dialog");
    };
    choose(recording_dialog(pid, false), IDCANCEL);
    const auto confirmation = recording_dialog(pid, true);
    check(LOWORD(SendMessageW(confirmation, DM_GETDEFID, 0, 0)) == IDNO,
          "The default action must not discard the recording");
    choose(confirmation, IDNO);
    const auto dialog = recording_dialog(pid, false);
    HWND filename{};
    wait_for([&] {
        // Only inspect visible filename fields belonging to this worker's private dialog.
        EnumChildWindows(dialog, [](HWND child, LPARAM arg) -> BOOL {
            wchar_t type[32]{};
            if (!IsWindowVisible(child) || !IsWindowEnabled(child) ||
                !GetClassNameW(child, type, static_cast<int>(std::size(type))) || _wcsicmp(type, L"Edit")) return TRUE;
            wchar_t value[96]{};
            DWORD_PTR length{};
            if (!SendMessageTimeoutW(child, WM_GETTEXT, std::size(value), reinterpret_cast<LPARAM>(value),
                                     SMTO_ABORTIFHUNG, 500, &length) || !std::wstring_view(value).starts_with(L"WSnip-")) return TRUE;
            *reinterpret_cast<HWND*>(arg) = child;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&filename));
        return filename != nullptr;
    }, "Find the prefilled recording filename");
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() / (L"WSnip-Retry-" + std::to_wstring(pid) + L"-" + std::to_wstring(GetTickCount64()));
    check(fs::create_directory(folder), "Reserve a private recording destination");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
    } cleanup{folder};
    const auto path = folder / L"retried.gif";
    send(filename, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(path.c_str()));
    choose(dialog, IDOK);
    wait_for([&] { return fs::is_regular_file(path) && !IsWindow(dialog); }, "Save the retained recording after cancelling once", 10000);
    std::ifstream stream(path, std::ios::binary);
    unsigned char header[10]{};
    stream.read(reinterpret_cast<char*>(header), sizeof(header));
    check(stream.good() && std::string_view(reinterpret_cast<char*>(header), 3) == "GIF" &&
          header[6] + 256 * header[7] == width && header[8] + 256 * header[9] == height,
          "Check the saved GIF dimensions after a cancelled Save As");
    stream.seekg(-1, std::ios::end);
    check(stream.get() == 0x3b, "Keep the complete GIF trailer");
    std::puts("Portable recording Save As, cancel, decline discard and save again passed.");
}

void exercise_recording(const wchar_t* file, bool retry) {
    // The tray forks a second WSnip process for the recording session.
    HWND controls{};
    wait_for([&] {
        controls = nullptr;
        while ((controls = FindWindowExW(nullptr, controls, L"WSnip.Recording", nullptr))) {
            if (IsWindowVisible(controls) && GetDlgItem(controls, 330)) return true;
        }
        return false;
    }, "Open recording controls");
    DWORD pid{};
    GetWindowThreadProcessId(controls, &pid);
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    check(process != nullptr, "Find the recording worker");
    struct Close { HANDLE handle; ~Close() { CloseHandle(handle); } } close{process};
    wchar_t image[32768]{};
    DWORD length = static_cast<DWORD>(std::size(image));
    check(QueryFullProcessImageNameW(process, 0, image, &length) && !_wcsicmp(image, file),
          "Recording controls should belong to this portable");
    if (retry) retry_recording_save(controls, pid);
    else dismiss(controls);
    wait_for([&] { return WaitForSingleObject(process, 0) == WAIT_OBJECT_0; }, "Release the recording worker");
}

void select_region(HWND overlay, LONG x, LONG y) {
    POINT start{x, y};
    check(ScreenToClient(overlay, &start) != FALSE, "Convert the selection to display pixels");
    const auto a = MAKELPARAM(start.x, start.y);
    const auto b = MAKELPARAM(start.x + width, start.y + height);
    send(overlay, WM_LBUTTONDOWN, MK_LBUTTON, a);
    send(overlay, WM_MOUSEMOVE, MK_LBUTTON, b);
    send(overlay, WM_LBUTTONUP, 0, b);
}

bool clipboard_matches(DWORD previous, int expected_width = width, int expected_height = height, POINT offset = {},
                       std::vector<DWORD>* fixture = nullptr, const std::vector<DWORD>* release = nullptr) {
    if (GetClipboardSequenceNumber() == previous || !IsClipboardFormatAvailable(CF_DIBV5) || !OpenClipboard(nullptr))
        return false;
    struct Close { ~Close() { CloseClipboard(); } } close;
    const auto data = GetClipboardData(CF_DIBV5);
    if (!data || GlobalSize(data) < sizeof(BITMAPV5HEADER)) return false;
    const auto header = static_cast<const BITMAPV5HEADER*>(GlobalLock(data));
    if (!header) return false;
    struct Unlock {
        HGLOBAL memory;
        void reset() { if (memory) GlobalUnlock(memory); memory = nullptr; }
        ~Unlock() { reset(); }
    } unlock{data};
    const auto sequence = GetClipboardSequenceNumber();
    // Diagnostics are limited to the fixture's size and failed checkpoints.
    static DWORD last_report{};
    const auto failed = [&](const char* reason) {
        if (last_report != GetClipboardSequenceNumber()) {
            last_report = GetClipboardSequenceNumber();
            std::printf("Fixture check %s, expected %dx%d, measured %ldx%ld\n", reason, expected_width,
                        expected_height, header->bV5Width, header->bV5Height);
        }
        return false;
    };
    if (header->bV5Size != sizeof(*header) || header->bV5Width != expected_width || header->bV5Height != -expected_height ||
        header->bV5BitCount != 32) return failed("dimensions");
    if (GlobalSize(data) < sizeof(BITMAPV5HEADER) + static_cast<size_t>(expected_width) * expected_height * sizeof(DWORD))
        return failed("buffer");
    const auto pixels = reinterpret_cast<const DWORD*>(header + 1);
    for (const auto p : {POINT{46, 40}, POINT{552, 45}, POINT{282, 267}}) {
        if (offset.x + p.x < 0 || offset.x + p.x >= expected_width || offset.y + p.y < 0 || offset.y + p.y >= expected_height)
            return false;
        const auto sample = pixels[static_cast<size_t>(offset.y + p.y) * expected_width + offset.x + p.x];
        if (std::abs(GetBValue(sample) - GetRValue(background)) > 3 ||
            std::abs(GetGValue(sample) - GetGValue(background)) > 3 ||
            std::abs(GetRValue(sample) - GetBValue(background)) > 3) return failed("chart");
    }
    const auto count = static_cast<size_t>(expected_width) * expected_height;
    if (fixture) fixture->assign(pixels, pixels + count);
    if (release) {
        // The owner can change the clipboard sequence at exit. Recheck the
        // complete, previously verified DIB under this lock before releasing it.
        check(!fixture && release->size() == count && std::equal(release->begin(), release->end(), pixels),
              "Refuse to clear a replacement bitmap");
        unlock.reset();
        check(sequence && sequence == GetClipboardSequenceNumber() && EmptyClipboard(),
              "Release only the unchanged hosted test bitmap");
    }
    return true;
}

void check_chart_margin(const std::vector<DWORD>& image) {
    check(image.size() == width * height, "Expected a complete synthetic chart");
    // A shadow in the reference can be mistaken for a failed undo later.
    // The lower 32 rows of this generated SDR fixture are a single flat color.
    const auto first = image.end() - 32 * width;
    check(std::all_of(first, image.end(), [](DWORD pixel) {
        return GetBValue(pixel) == GetRValue(background) && GetGValue(pixel) == GetGValue(background) &&
               GetRValue(pixel) == GetBValue(background);
    }), "A transient window or shadow reached the synthetic chart margin");
}

void check_rectangle(const std::vector<DWORD>& clean, const std::vector<DWORD>& drawn) {
    check(clean.size() == width * height && drawn.size() == clean.size(), "A mark changed the crop bounds");
    int left{}, right{}, top{}, bottom{};
    int outside{}, x0 = width, x1{}, y0 = height, y1{};
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const auto index = static_cast<size_t>(y) * width + x;
        if (clean[index] == drawn[index]) continue;
        // The controlled chart is flat here. Allow the antialiased outline
        // at every target DPI but never another selection or toolbar.
        if (x < 126 || x > 464 || y < 28 || y > 112) {
            ++outside;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x + 1);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y + 1);
        }
        left += std::abs(x - 140) < 8;
        right += std::abs(x - 450) < 8;
        top += std::abs(y - 42) < 8;
        bottom += std::abs(y - 98) < 8;
    }
    if (outside)
        std::fprintf(stderr, "Synthetic chart: %d unexpected pixels in [%d,%d,%d,%d), edges %d/%d/%d/%d\n",
                     outside, x0, y0, x1, y1, left, right, top, bottom);
    check(!outside, "A mark changed pixels outside its bounding box");
    check(left >= 32 && right >= 32 && top >= 240 && bottom >= 240, "Expected four restored rectangle edges");
}

bool recognized_chart(DWORD previous) {
    if (GetClipboardSequenceNumber() == previous || !IsClipboardFormatAvailable(CF_UNICODETEXT) ||
        !OpenClipboard(nullptr)) return false;
    struct Close { ~Close() { CloseClipboard(); } } close;
    const auto data = GetClipboardData(CF_UNICODETEXT);
    if (!data) return false;
    const auto text = static_cast<const wchar_t*>(GlobalLock(data));
    if (!text) return false;
    struct Unlock { HGLOBAL memory; ~Unlock() { GlobalUnlock(memory); } } unlock{data};
    std::wstring letters;
    const auto limit = GlobalSize(data) / sizeof(wchar_t);
    for (size_t i = 0; i < limit && text[i] && letters.size() < 128; ++i) {
        if (text[i] >= L'A' && text[i] <= L'Z') letters.push_back(text[i]);
        if (text[i] >= L'a' && text[i] <= L'z') letters.push_back(static_cast<wchar_t>(text[i] - L'a' + L'A'));
    }
    return letters.find(L"DESKTOP") != letters.npos || letters.find(L"TOOLS") != letters.npos;
}

void test(const wchar_t* file, bool retry) {
    check(!FindWindowW(tray, nullptr), "Expected a clean desktop without another instance");
    RECT work{};
    check(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) && work.right - work.left >= 820 && work.bottom - work.top >= 560,
          "Fit the portable test chart");
    const auto x = (work.left + work.right - width) / 2, y = (work.top + work.bottom - height) / 2;
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = paint_source;
    cls.lpszClassName = L"WSnip.PortableFixture";
    check(RegisterClassW(&cls) != 0, "Register portable fixture");
    const auto panel = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
        x - 64, y - 64, width + 128, height + 128, nullptr, nullptr, cls.hInstance, nullptr);
    check(panel != nullptr, "Create portable fixture");
    struct Panel { HWND window; ~Panel() { DestroyWindow(window); } } source{panel};
    UpdateWindow(panel);
    DwmFlush();
    const Process app(file, L"--tray");
    const auto host = app.shown(tray, false);
    const auto invoke = [&](const wchar_t* command) {
        Process(file, command).expect_exit();
        check(app.find(tray, false) == host, "Existing tray should receive forwarded commands");
    };
    const auto selected = [&] {
        select_region(app.shown(selection), x, y);
    };
    const auto closed = [&] {
        wait_for([&] { return !app.find(selection, false); }, "Selection window did not close");
        send(host, WM_NULL);
    };
    std::puts("Tray ready. Verify hotkey routing and cancellation.");
    check(PostMessageW(host, WM_HOTKEY, 100, MAKELPARAM(MOD_ALT | MOD_CONTROL, 'A')), "Post a region hotkey");
    dismiss(app.shown(selection));
    closed();

    std::puts("Open the tray popup and start region capture from its first command with the keyboard.");
    require_input_desktop();
    check(SetCursorPos(work.left + 52, work.top + 48) != FALSE, "Place the tray menu inside the test desktop");
    check(PostMessageW(host, wsnip::win::tray_event, 0, MAKELPARAM(WM_CONTEXTMENU, 1)) != FALSE, "Open the tray popup");
    HWND menu{};
    wait_for([&] { menu = app.find(L"#32768"); return menu != nullptr; }, "The tray popup did not appear");
    GUITHREADINFO thread_info{};
    thread_info.cbSize = sizeof(thread_info);
    const DWORD menu_thread = GetWindowThreadProcessId(menu, nullptr);
    wait_for([&] { return GetGUIThreadInfo(menu_thread, &thread_info) && (thread_info.flags & GUI_INMENUMODE); },
             "The application must own a live menu");
    check(desktop_test::choose_menu_edge(host, menu, false, 1), "Navigate to the region command in the tray popup");
    HWND from_tray{};
    wait_for([&] { from_tray = app.find(selection); return from_tray != nullptr; },
             "Tray selection did not start region capture");
    check(!IsWindowVisible(menu), "Dismiss the menu before selecting a region");
    dismiss(from_tray);
    closed();

    std::puts("Forward --capture, select, copy and verify bitmap dimensions and colors.");
    invoke(L"--capture");
    selected();
    auto sequence = GetClipboardSequenceNumber();
    send(app.shown(selection), WM_KEYDOWN, VK_RETURN, 1);
    closed();
    wait_for([&] { return clipboard_matches(sequence); }, "Expected the selected bitmap on the clipboard");

    std::puts("Repaint the source and verify --repeat reads the new pixels.");
    background = RGB(64, 151, 79);
    RedrawWindow(panel, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    DwmFlush();
    sequence = GetClipboardSequenceNumber();
    invoke(L"--repeat");
    wait_for([&] { return clipboard_matches(sequence); }, "Repeat should read fresh pixels at the same coordinates");

    std::puts("Open a clipboard pin and a new selection pin.");
    invoke(L"--pin-clipboard");
    dismiss(app.shown(pin));
    invoke(L"--pin");
    selected();
    send(app.shown(selection), WM_KEYDOWN, VK_RETURN, 1);
    closed();
    dismiss(app.shown(pin));

    std::puts("Launch and cancel long capture and recording before encoding.");
    invoke(L"--scroll");
    selected();
    closed();
    dismiss(app.shown(L"WSnip.LongShot"));
    invoke(L"--record");
    selected();
    closed();
    exercise_recording(file, false);
    send(host, WM_NULL);

    std::puts("Recognize the test chart with silent OCR.");
    sequence = GetClipboardSequenceNumber();
    invoke(L"--silent-ocr");
    selected();
    closed();
    wait_for([&] { return recognized_chart(sequence); }, "Read the test chart from the OCR clipboard result", 12000);

    std::puts("Open the formula review and cancel.");
    invoke(L"--latex");
    app.shown(selection);
    check(!app.find(L"WSnip.Ocr"), "Dismiss the copied OCR notice before starting the next selection");
    selected();
    closed();
    dismiss(app.shown(L"WSnip.Ocr"));

    std::puts("Open shelf, text translation and settings on the same tray process.");
    invoke(L"--shelf");
    dismiss(app.shown(L"WSnip.Shelf"));
    invoke(L"--text-translate");
    dismiss(app.shown(L"WSnip.Translate"));
    invoke(L"--settings");
    const auto settings = app.shown(L"WSnip.Settings");
    auto tips = app.find(L"WSnip.QuickTips");
    if (!tips) {
        const auto help = GetDlgItem(settings, wsnip::win::QuickTipsId);
        check(help && PostMessageW(help, BM_CLICK, 0, 0), "Reopen Quick Tips from settings");
        tips = app.shown(L"WSnip.QuickTips");
    }
    dismiss(tips);
    dismiss(settings);
    send(host, WM_NULL);

    std::puts("Check registered shortcuts via keyboard input and drag the real selection.");
    check(SetWindowPos(panel, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW),
          "Raise the test chart");
    DwmFlush();
    // No settling delay here. A fading tips window must never show up in
    // the pixels captured by a shortcut immediately after closing it.
    key_press('A', Chord::CtrlAlt);
    const auto overlay = app.shown(selection);
    wait_for([&] { return GetForegroundWindow() == overlay; }, "Focus the shortcut capture");
    drag_region(overlay, x, y);
    sequence = GetClipboardSequenceNumber();
    key_press(VK_RETURN);
    closed();
    std::vector<DWORD> clean;
    wait_for([&] { return clipboard_matches(sequence, width, height, {}, &clean); }, "Check the mouse drag dimensions and pixels");
    check_chart_margin(clean);

    std::puts("Repeat with Ctrl+Alt+F and toggle the same clipboard pin twice.");
    sequence = GetClipboardSequenceNumber();
    key_press('F', Chord::CtrlAlt);
    wait_for([&] { return clipboard_matches(sequence); }, "Repeat the mouse selection with the global shortcut");
    key_press('T', Chord::CtrlAlt);
    const auto hotkey_pin = app.shown(pin);
    key_press('P', Chord::CtrlAlt);
    wait_for([&] { return IsWindow(hotkey_pin) && !IsWindowVisible(hotkey_pin); }, "Hide the pin without deleting it");
    key_press('P', Chord::CtrlAlt);
    wait_for([&] { return IsWindowVisible(hotkey_pin); }, "Show the original pin");
    dismiss(hotkey_pin);
    send(host, WM_NULL);

    std::puts("Toggle the shelf, cancel a countdown, capture the monitor and cancel a recording selection.");
    key_press('Q', Chord::CtrlAlt);
    app.shown(L"WSnip.Shelf");
    key_press('Q', Chord::CtrlAlt);
    wait_for([&] { return !app.find(L"WSnip.Shelf"); }, "Close the shelf with the same shortcut");
    key_press('W', Chord::CtrlAlt);
    app.shown(L"WSnip.Countdown");
    key_press('W', Chord::CtrlAlt);
    wait_for([&] { return !app.find(L"WSnip.Countdown"); }, "Cancel delayed capture");
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    check(SetCursorPos(x, y) && GetMonitorInfoW(MonitorFromPoint({x, y}, MONITOR_DEFAULTTONEAREST), &monitor),
          "Measure the test monitor");
    const auto bounds = monitor.rcMonitor;
    sequence = GetClipboardSequenceNumber();
    key_press('S', Chord::CtrlAlt);
    wait_for([&] {
        return clipboard_matches(sequence, bounds.right - bounds.left, bounds.bottom - bounds.top,
                                 {x - bounds.left, y - bounds.top});
    }, "Check the monitor capture size and chart pixels");
    key_press('R', Chord::CtrlAlt);
    const auto recording = app.shown(selection);
    wait_for([&] { return GetForegroundWindow() == recording; }, "Focus recording selection");
    key_press(VK_ESCAPE);
    closed();

    std::vector<DWORD> copy;
    for (const bool redo : {false, true, false, true, false, true}) {
        std::puts(redo ? "Restore the rectangle and check all four edges." : "Ignore early Enter and undo the rectangle.");
        check(SetWindowPos(panel, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW),
              "Expose the same test chart");
        DwmFlush();
        key_press('A', Chord::CtrlAlt);
        const auto canvas = app.shown(selection);
        wait_for([&] { return GetForegroundWindow() == canvas; }, "Focus the annotation canvas");
        drag_region(canvas, x, y);
        sequence = GetClipboardSequenceNumber();
        key_press('R');
        drag_region(canvas, x + 140, y + 42, 310, 56, true);
        check(app.find(selection) == canvas && GetClipboardSequenceNumber() == sequence,
              "Enter during an unfinished mark must not export the clean chart");
        key_press('Z', Chord::Ctrl);
        if (redo) key_press('Y', Chord::Ctrl);
        key_press('C');
        closed();
        wait_for([&] { return clipboard_matches(sequence, width, height, {}, &copy); }, "Copy the annotated chart");
        check_chart_margin(copy);
        if (redo) check_rectangle(clean, copy);
        else check(copy == clean, "Undo must restore every original chart pixel");
    }
    // A fresh desktop on this window station will inherit the same clipboard.
    wait_for([&] { return clipboard_matches(sequence, width, height, {}, nullptr, &copy); },
             "Recheck the final chart before closing its owner");
    std::puts("Released the verified hosted bitmap.");
    if (retry) {
        invoke(L"--record");
        selected();
        closed();
        exercise_recording(file, true);
        send(host, WM_NULL);
    }
    check(PostMessageW(host, WM_CLOSE, 0, 0), "Close the test application");
    app.expect_exit();
    std::puts("Portable end-to-end checks passed.");
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    const bool retry = argc == 3 && std::wstring_view(argv[2]) == L"--retry-save";
    if ((argc != 2 && !retry) || !hosted_fixture()) return 77;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    test(argv[1], retry);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "Portable check failed: %s\n", error.what());
    return 1;
}
