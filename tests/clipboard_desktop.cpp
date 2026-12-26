#include "win/image_clipboard.hpp"
#include "win/shelf_items.hpp"

#include <chrono>
#include <cstdio>
#include <semaphore>
#include <string_view>
#include <shlobj.h>
#include <stdexcept>
#include <thread>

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
    if (GetForegroundWindow() == window) return;
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetForegroundWindow(window);
    bool activated = await([=] { return GetForegroundWindow() == window; }, 120);
    if (!activated) {
        RECT frame{};
        GetWindowRect(window, &frame);
        POINT caption{frame.left + 132, frame.top + 18};
        if (GetAncestor(WindowFromPoint(caption), GA_ROOT) == window && SetCursorPos(caption.x, caption.y)) {
            INPUT click[2]{};
            click[0].type = click[1].type = INPUT_MOUSE;
            click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
            click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            activated = SendInput(2, click, sizeof(INPUT)) == 2 && await([=] { return GetForegroundWindow() == window; });
        }
        if (!activated) {
            wchar_t type[64]{}, front[64]{}, hit[64]{};
            GetClassNameW(window, type, static_cast<int>(std::size(type)));
            GetClassNameW(GetForegroundWindow(), front, static_cast<int>(std::size(front)));
            GetClassNameW(WindowFromPoint(caption), hit, static_cast<int>(std::size(hit)));
            std::printf("Focus target class=%ls current=%ls hit=%ls visible=%d\n", type, front, hit, IsWindowVisible(window));
        }
    }
    SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    require(activated, "The clipboard test needs an unlocked foreground desktop");
}

struct PasteMessage {
    LONG phase;
    DWORD units;
    wchar_t line[1024];
};

int read_console_line(std::wstring_view title) {
    const auto mapping_name = L"Local\\" + std::wstring(title);
    const auto mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, mapping_name.c_str());
    if (!mapping) return 1;
    auto* message = static_cast<PasteMessage*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(PasteMessage)));
    if (!message) { CloseHandle(mapping); return 2; }
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const bool ready = SetConsoleMode(input, ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_EXTENDED_FLAGS) &&
        SetConsoleTitleW(std::wstring(title).c_str());
    InterlockedExchange(&message->phase, ready ? 1 : -1);
    if (ready) {
        const bool read = ReadConsoleW(input, message->line, static_cast<DWORD>(std::size(message->line)), &message->units, nullptr);
        InterlockedExchange(&message->phase, read ? 2 : -2);
        // Keep the window open while the parent checks the clipboard's focus transition.
        if (read) Sleep(20'000);
    }
    UnmapViewOfFile(message);
    CloseHandle(mapping);
    return ready ? 0 : 3;
}

class TestConsole {
public:
    ~TestConsole() {
        if (job_) CloseHandle(job_);
        if (message_) UnmapViewOfFile(message_);
        if (mapping_) CloseHandle(mapping_);
    }

    HWND start() {
        wchar_t system[MAX_PATH]{}, program[32768]{};
        const auto size = GetSystemDirectoryW(system, MAX_PATH);
        const auto length = GetModuleFileNameW(nullptr, program, static_cast<DWORD>(std::size(program)));
        require(size && size < MAX_PATH && length && length < std::size(program), "Locate the classic console host and fixture");
        const auto console = std::filesystem::path(system) / L"conhost.exe";
        const auto title = L"WSnip paste fixture " + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        const auto mapping_name = L"Local\\" + title;
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(PasteMessage), mapping_name.c_str());
        require(mapping_ && GetLastError() != ERROR_ALREADY_EXISTS, "Create private console fixture result");
        message_ = static_cast<PasteMessage*>(MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(PasteMessage)));
        require(message_ != nullptr, "Map the console fixture result");
        auto command = L"\"" + console.native() + L"\" \"" + program + L"\" --read-console \"" + title + L"\"";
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
        require(await([&] { return phase() != 0; }, 5000) && phase() == 1, "Wait for the console reader");
        require(await([&] { return (window = FindWindowW(L"ConsoleWindowClass", title.c_str())) != nullptr && IsWindowVisible(window); }, 5000),
                "Find the visible test console");
        return window;
    }

    std::filesystem::path paste_path() const {
        INPUT input[4]{};
        const WORD keys[]{VK_CONTROL, 'V', 'V', VK_CONTROL};
        for (int i = 0; i < 4; ++i) {
            input[i].type = INPUT_KEYBOARD;
            input[i].ki.wVk = keys[i];
            if (i >= 2) input[i].ki.dwFlags = KEYEVENTF_KEYUP;
        }
        require(SendInput(4, input, sizeof(INPUT)) == 4, "Paste in the focused console");
        await([] { return false; }, 200);
        INPUT enter[2]{};
        enter[0].type = enter[1].type = INPUT_KEYBOARD;
        enter[0].ki.wVk = enter[1].ki.wVk = VK_RETURN;
        enter[1].ki.dwFlags = KEYEVENTF_KEYUP;
        require(SendInput(2, enter, sizeof(INPUT)) == 2, "Submit the console input line");
        require(await([&] { return phase() != 1; }, 3000) && phase() == 2, "Read the pasted console input");
        std::wstring_view line(message_->line, std::min<size_t>(message_->units, std::size(message_->line)));
        while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n')) line.remove_suffix(1);
        std::printf("The console read %zu UTF-16 units\n", line.size());
        return std::filesystem::path(line);
    }

private:
    LONG phase() const { return InterlockedCompareExchange(&message_->phase, 0, 0); }
    HANDLE job_{}, mapping_{};
    PasteMessage* message_{};
};

bool has_path() { return IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE; }

void same_process_paste(HWND host) {
    Image pixels(3840, 2160);
    for (int y = 0; y < pixels.height(); ++y) {
        auto* row = pixels.row(y);
        for (int x = 0; x < pixels.width(); ++x)
            row[x] = (x / 11 + 3 * y) % 17 < 6 ? 0xff31476cu : 0xfff7f3d9u;
    }
    const auto original = std::make_shared<const Image>(std::move(pixels));
    require(clipboard.copy(host, original), "Offer a full-size screenshot");
    using Clock = std::chrono::steady_clock;
    using Millis = std::chrono::duration<double, std::milli>;
    const auto start = Clock::now();
    const auto shared = clipboard.paste(host);
    const auto obtained = Clock::now();
    require(shared == original, "A full-size paste shares the original allocation");
    // Force the external path through the same delayed Windows clipboard.
    // Measure just retrieving pixels, without creating a pin or drawing it.
    const auto from_windows = paste_image(host);
    const auto decoded = Clock::now();
    require(from_windows.bounds() == shared->bounds() &&
            std::ranges::equal(from_windows.pixels(), shared->pixels()), "Windows and local paste agree at 4K");
    std::printf("Paste 3840x2160 shared %.3f ms, Windows %.3f ms, exact\n",
                Millis(obtained - start).count(), Millis(decoded - obtained).count());
}

void clipboard_contention(HWND host) {
    require(copy_text(host, L"initial"), "Prepare a clipboard contention test");
    const auto contend = [&](bool release_early, auto action) {
        std::binary_semaphore ready{0}, begin{0}, done{0};
        bool locked = false;
        std::jthread reader([&] {
            const auto deadline = GetTickCount64() + 300;
            do {
                if (OpenClipboard(nullptr)) { locked = true; break; }
                Sleep(5);
            } while (GetTickCount64() < deadline);
            ready.release();
            if (!locked) return;
            begin.acquire();
            if (release_early) Sleep(10);
            else (void)done.try_acquire_for(std::chrono::seconds(2));
            CloseClipboard();
        });
        ready.acquire();
        require(locked, "Lock the clipboard from a separate reader");
        begin.release();
        const bool ok = action();
        done.release();
        return ok;
    };
    require(contend(true, [&] { return copy_text(host, L"after reader"); }),
            "Publish when the other reader releases its brief lock");
    require(contend(true, [&] { return clipboard_text(host) == L"after reader"; }),
            "Read the clipboard after a short lock");
    require(!contend(false, [&] { return copy_text(host, L"blocked"); }) && clipboard_text(host) == L"after reader",
            "A busy clipboard fails without emptying existing data");
    const auto pixels = std::make_shared<const Image>(31, 23, 0xff315f81u);
    require(contend(true, [&] { return clipboard.copy(host, pixels); }) && clipboard.paste(host) == pixels,
            "A short read lock must not force an eager copy of the screenshot");
    std::puts("Clipboard contention: brief read/write locks, retained lock and delayed image passed");
}

void verify(HWND host) {
    focus(host);
    clipboard_contention(host);
    same_process_paste(host);
    Image frame(47, 32, 0xff4477aau);
    frame.row(0)[0] = 0;
    const auto source = std::make_shared<const Image>(std::move(frame));
    uint64_t ticket{};
    require(clipboard.copy(host, source, &ticket) && !has_path(), "Ordinary windows get an image without text");
    const auto pinned = clipboard.paste(host);
    require(pinned == source && clipboard.paste(host) == pinned, "Paste the original pixels without a PNG round trip");
    TestConsole console;
    const auto terminal = console.start();
    focus(terminal);
    require(await(has_path), "Focus on a console offers a path");
    require(clipboard.paste(host) == source, "A projected terminal path still pastes the original image");
    // Conhost must request the delayed text before this process reads it.
    const auto path = console.paste_path();
    require(path.is_absolute() && path.filename() == L"WSnip.png" && std::filesystem::exists(path),
            "Ctrl+V creates and enters the temporary PNG path");
    require(clipboard_text(host) == path.native(), "Console text matches the clipboard path exactly");
    std::puts("Classic console Ctrl+V delivered the exact delayed PNG path");
    const auto loaded = load_image(path);
    require(loaded.bounds() == source->bounds() && std::ranges::equal(loaded.pixels(), source->pixels()),
            "Temporary PNG preserves the exact source pixels and alpha");
    require(IsClipboardFormatAvailable(CF_DIBV5) && IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)),
            "The path offer still supports image and Explorer paste");
    focus(host);
    require(await([] { return !has_path(); }), "Leaving the console removes path text");
    require(clipboard.snapshot(host, ticket) == source && std::filesystem::exists(path), "Keep the original receipt and previously delivered path");
    require(copy_text(host, L"replacement clipboard content"), "Copy new content from outside the screenshot clipboard");
    require(!clipboard.paste(host) && !clipboard.snapshot(host, ticket),
            "A text replacement wins even before the clipboard listener is pumped");
    require(await([&] { return !std::filesystem::exists(path); }), "Delete the PNG when clipboard ownership changes");
    focus(terminal);
    pump();
    require(clipboard_text(host) == L"replacement clipboard content" && !clipboard.snapshot(host, ticket),
            "New clipboard content survives later focus changes");

    require(clipboard.copy(host, source) && has_path(), "Copy while a terminal is already active");
    // An external reader can still be releasing the freshly copied item.
    // Wait for the test to own the lock before exercising the retry path.
    require(await([&] { return OpenClipboard(host) != FALSE; }, 300), "Simulate a clipboard reader holding its lock");
    clipboard.set_adaptive(false);
    CloseClipboard();
    require(await([] { return !has_path(); }), "Retry a format change after another window releases the clipboard");
    require(clipboard.copy(host, source, &ticket) && !has_path(), "Respect the disabled setting in a terminal");
    require(clipboard.paste(host) == pinned, "The existing pin outlives a clipboard change");
    require(copy_image(host, Image(31, 17, 0xff7acc33u)), "Replace a pending offer with a new image");
    const auto replacement = clipboard.paste(host);
    require(replacement && replacement != source && replacement->bounds() == Rect{0, 0, 31, 17} &&
            replacement->row(0)[0] == 0xff7acc33u && !clipboard.snapshot(host, ticket),
            "Read a replacement from Windows while the previous receipt expires");
    focus(host);
    require(clipboard.copy(host, source, nullptr, CaptureClipboard::Copy::WithPath) && has_path(),
            "Explicit path copy works outside a terminal even when adaptation is off");
    const auto explicit_path = std::filesystem::path(clipboard_text(host));
    require(std::filesystem::exists(explicit_path), "Explicit path copy renders the file on demand");

    // Verify filename template applies to both Explorer FILEDESCRIPTORW and terminal paste (with quoting on spaces).
    clipboard.set_filename_template(L"My Shot {w}x{h}");
    require(clipboard.copy(host, source, nullptr, CaptureClipboard::Copy::WithPath) && has_path(),
            "Copy with custom spaced filename template");
    {
        const auto desc_fmt = RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW);
        require(OpenClipboard(host) != FALSE, "Open clipboard to inspect FILEDESCRIPTORW");
        const auto handle = GetClipboardData(desc_fmt);
        const auto* group = handle ? static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(handle)) : nullptr;
        const std::wstring desc_name = (group && group->cItems == 1) ? std::wstring(group->fgd[0].cFileName) : std::wstring{};
        if (group) GlobalUnlock(handle);
        CloseClipboard();
        require(desc_name.starts_with(L"My Shot 47x32") && desc_name.ends_with(L".png"),
                "Explorer FILEDESCRIPTORW uses configured filename template");
        const auto quoted_text = clipboard_text(host);
        require(quoted_text.size() >= 4 && quoted_text.front() == L'"' && quoted_text.back() == L'"',
                "Terminal path with spaces in filename template is double-quoted");
        const auto templated_path = std::filesystem::path(quoted_text.substr(1, quoted_text.size() - 2));
        require(templated_path.filename() == desc_name && std::filesystem::exists(templated_path),
                "Materialized terminal PNG matches configured filename template");
        clipboard.set_filename_template({});
        clipboard.close(host);
        require(!has_path() && IsClipboardFormatAvailable(CF_DIBV5) && !std::filesystem::exists(templated_path),
                "Exit preserves the image and clears the ephemeral path");
    }

    // A host without a clipboard listener writes eager formats. A receipt
    // must never resolve to an unrelated image after clipboard replacement.
    CaptureClipboard eager;
    auto pixels = std::make_shared<const Image>(64, 37, 0xffaa3388u);
    std::weak_ptr<const Image> old_pixels = pixels;
    uint64_t first{};
    require(eager.copy(host, std::move(pixels), &first), "Copy without a listener");
    require(old_pixels.expired(), "An eager copy does not retain the original");
    const auto decoded = eager.snapshot(host, first);
    require(decoded && decoded->bounds() == Rect{0, 0, 64, 37} && decoded->row(0)[0] == 0xffaa3388u,
            "Decode the current eager image by its receipt");
    require(copy_image(host, *source) && !eager.snapshot(host, first) && decoded->row(0)[0] == 0xffaa3388u,
            "A replacement invalidates the receipt and leaves the prior snapshot intact");
    const auto pasted = eager.paste(host);
    require(pasted && pasted != source && std::ranges::equal(pasted->pixels(), source->pixels()),
            "Paste reads the latest external PNG without a live offer");
    eager.close(host);
}
} // namespace

int main(int argc, char** argv) {
    wchar_t enabled[4]{};
    if (GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", enabled, 4) != 1 || enabled[0] != L'1') return 77;
    if (argc == 3 && std::string_view(argv[1]) == "--read-console") {
        int count{};
        const auto arguments = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!arguments || count != 3) return 2;
        const std::wstring title(arguments[2]);
        LocalFree(arguments);
        return read_console_line(title);
    }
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
