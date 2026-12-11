#include "win/image_clipboard.hpp"
#include "win/shelf_items.hpp"

#include <cstdio>
#include <shlobj.h>
#include <stdexcept>
#include <string_view>

namespace {
using namespace wsnip;
using namespace wsnip::win;

CaptureClipboard clipboard;

void require(bool result, const char* stage) {
    if (!result) throw std::runtime_error(stage);
}

LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM key, LPARAM value) {
    if (clipboard.message(message, key, value)) return 0;
    return DefWindowProcW(window, message, key, value);
}

void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

template<class Condition>
bool await(Condition ready, unsigned ms = 1000) {
    const auto deadline = GetTickCount64() + ms;
    do {
        pump();
        if (ready()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
    return false;
}

void focus(HWND window) {
    const auto active = [=] { return GetForegroundWindow() == window; };
    if (active()) return;
    if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
    SetForegroundWindow(window);
    if (await(active, 300)) return;

    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    RECT client{};
    const bool client_known = GetClientRect(window, &client) != FALSE;
    POINT pointer{client.right / 2, client.bottom / 2};
    const bool moved = client_known && ClientToScreen(window, &pointer) && SetCursorPos(pointer.x, pointer.y);
    const bool hit_target = moved && GetAncestor(WindowFromPoint(pointer), GA_ROOT) == window;
    INPUT click[2]{};
    click[0].type = click[1].type = INPUT_MOUSE;
    click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    const bool activated = hit_target && SendInput(2, click, sizeof(INPUT)) == 2 && await(active);
    SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (!activated) std::printf("Activation failed: visible=%d moved=%d hit=%d\n", IsWindowVisible(window), moved, hit_target);
    require(activated, "The clipboard test needs an unlocked foreground desktop");
}

class TestConsole {
public:
    ~TestConsole() {
        if (job_) CloseHandle(job_);
    }

    HWND start() {
        wchar_t system[MAX_PATH]{};
        const auto size = GetSystemDirectoryW(system, MAX_PATH);
        require(size && size < MAX_PATH, "Locate the classic console host");
        const auto directory = std::filesystem::path(system);
        const auto console = directory / L"conhost.exe";
        const auto cmd = directory / L"cmd.exe";
        const auto title = L"WSnip clipboard test " + std::to_wstring(GetCurrentProcessId());
        auto command = L"\"" + console.native() + L"\" \"" + cmd.native() + L"\" /d /q /k title " + title;
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(job_ && SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)),
                "Create a job for the test console");
        PROCESS_INFORMATION process{};
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        require(CreateProcessW(console.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NEW_CONSOLE,
                               nullptr, nullptr, &startup, &process), "Start the test console");
        const bool owned = AssignProcessToJobObject(job_, process.hProcess) != FALSE;
        if (owned) ResumeThread(process.hThread);
        else TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        require(owned, "Ensure the test console exits");
        HWND window{};
        const auto visible_console = [&] {
            for (HWND candidate = FindWindowExW(nullptr, nullptr, L"ConsoleWindowClass", nullptr); candidate;
                 candidate = FindWindowExW(nullptr, candidate, L"ConsoleWindowClass", nullptr)) {
                if (!IsWindowVisible(candidate)) continue;
                DWORD owner{};
                GetWindowThreadProcessId(candidate, &owner);
                wchar_t label[256]{};
                const int length = GetWindowTextW(candidate, label, static_cast<int>(std::size(label)));
                const bool tagged = length > 0 && std::wstring_view(label, length).find(title) != std::wstring_view::npos;
                if (owner == process.dwProcessId || tagged) {
                    std::printf("Found visible fixture console by process=%d or title=%d\n", owner == process.dwProcessId, tagged);
                    window = candidate;
                    return true;
                }
            }
            return false;
        };
        require(await(visible_console, 5000), "Find the visible test console");
        return window;
    }

private:
    HANDLE job_{};
};

bool has_path() { return IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE; }

void verify(HWND host) {
    focus(host);
    Image source(47, 32, 0xff4477aau);
    source.row(0)[0] = 0;
    uint64_t ticket{};
    require(clipboard.copy(host, source, &ticket) && !has_path(), "Ordinary windows get an image without text");
    TestConsole console;
    const auto terminal = console.start();
    focus(terminal);
    require(await(has_path), "Focus on a console offers a path");
    const auto path = std::filesystem::path(clipboard_text(host));
    if (!path.is_absolute() || path.extension() != L".png") {
        const bool opened = OpenClipboard(host) != FALSE;
        const auto open_error = opened ? 0ul : GetLastError();
        SetLastError(ERROR_SUCCESS);
        const auto raw = opened ? GetClipboardData(CF_UNICODETEXT) : nullptr;
        const auto read_error = raw ? 0ul : GetLastError();
        const auto raw_bytes = raw ? GlobalSize(raw) : 0;
        if (opened) CloseClipboard();
        ComPtr<IDataObject> data;
        const auto ole = OleGetClipboard(data.GetAddressOf());
        FORMATETC request{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        const auto format = SUCCEEDED(ole) && data ? data->QueryGetData(&request) : E_FAIL;
        const auto render = SUCCEEDED(format) ? data->GetData(&request, &medium) : E_FAIL;
        const auto ole_bytes = SUCCEEDED(render) && medium.tymed == TYMED_HGLOBAL ? GlobalSize(medium.hGlobal) : 0;
        if (SUCCEEDED(render)) ReleaseStgMedium(&medium);
        std::printf("Terminal path: empty=%d absolute=%d .png=%d clipboard_open=%d open_error=%lu read_error=%lu raw_size=%zu\n",
                    path.empty(), path.is_absolute(), path.extension() == L".png", opened, open_error, read_error, raw_bytes);
        std::printf("OLE path: object=%08lx format=%08lx render=%08lx size=%zu\n", static_cast<unsigned long>(ole),
                    static_cast<unsigned long>(format), static_cast<unsigned long>(render), ole_bytes);
    }
    require(path.is_absolute() && path.extension() == L".png", "Terminal text is an absolute PNG path");
    const auto loaded = load_image(path);
    require(loaded.bounds() == source.bounds() && std::ranges::equal(loaded.pixels(), source.pixels()),
            "Temporary PNG preserves the exact source pixels and alpha");
    require(IsClipboardFormatAvailable(CF_DIBV5) && IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)),
            "The path offer still supports image and Explorer paste");
    focus(host);
    require(await([] { return !has_path(); }), "Leaving the console removes path text");
    require(!clipboard.snapshot(host, ticket).empty() && std::filesystem::exists(path), "Keep the original receipt and previously delivered path");
    require(copy_text(host, L"replacement clipboard content"), "Copy new content from outside the screenshot clipboard");
    require(await([&] { return !std::filesystem::exists(path); }), "Delete the PNG when clipboard ownership changes");
    focus(terminal);
    pump();
    require(clipboard_text(host) == L"replacement clipboard content" && clipboard.snapshot(host, ticket).empty(),
            "New clipboard content survives later focus changes");

    require(clipboard.copy(host, source) && has_path(), "Copy while a terminal is already active");
    require(OpenClipboard(host), "Simulate a clipboard reader holding its lock");
    clipboard.set_adaptive(false);
    CloseClipboard();
    require(await([] { return !has_path(); }), "Retry a format change after another window releases the clipboard");
    require(clipboard.copy(host, source) && !has_path(), "Respect the disabled setting in a terminal");
    focus(host);
    require(clipboard.copy(host, source, nullptr, CaptureClipboard::Copy::WithPath) && has_path(),
            "Explicit path copy works outside a terminal even when adaptation is off");
    const auto explicit_path = std::filesystem::path(clipboard_text(host));
    require(std::filesystem::exists(explicit_path), "Explicit path copy renders the file on demand");
    clipboard.close(host);
    require(!has_path() && IsClipboardFormatAvailable(CF_DIBV5) && !std::filesystem::exists(explicit_path),
            "Exit preserves the image and clears the ephemeral path");
}
} // namespace

int main() {
    wchar_t enabled[4]{};
    if (GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", enabled, 4) != 1 || enabled[0] != L'1') return 77;
    if (FAILED(OleInitialize(nullptr))) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto module = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = dispatch;
    cls.hInstance = module;
    cls.lpszClassName = L"WSnip.ClipboardTest";
    RegisterClassW(&cls);
    const auto host = CreateWindowW(cls.lpszClassName, L"WSnip clipboard test", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                   60, 60, 480, 240, nullptr, nullptr, module, nullptr);
    int result = 2;
    if (host) {
        clipboard.open(host);
        try {
            verify(host);
            std::puts("Clipboard desktop test passed");
            result = 0;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            clipboard.close(host);
            result = 1;
        }
        DestroyWindow(host);
    }
    OleUninitialize();
    return result;
}
