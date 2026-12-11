#include <windows.h>

#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>

namespace {
std::wstring object_name(HANDLE object) {
    wchar_t name[128]{};
    DWORD bytes{};
    if (!object || !GetUserObjectInformationW(object, UOI_NAME, name, sizeof(name), &bytes)) return {};
    return name;
}

struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};

struct Desktop {
    HDESK value{};
    ~Desktop() { if (value) CloseDesktop(value); }
};

struct RestoreDesktop {
    HDESK original{};
    ~RestoreDesktop() {
        if (original && !SwitchDesktop(original)) {
            std::fprintf(stderr, "Cannot restore the original desktop: %lu\n", GetLastError());
        }
    }
};

// Quote one argument for the child program's Windows CRT parser.
std::wstring quote_argument(std::wstring_view input) {
    std::wstring quoted(1, L'"');
    unsigned backslashes = 0;
    for (const auto ch : input) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        quoted.append(ch == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        quoted += ch;
        backslashes = 0;
    }
    quoted.append(backslashes * 2, L'\\');
    quoted += L'"';
    return quoted;
}

int failure(const char* action) {
    std::fprintf(stderr, "%s failed: Win32 error %lu\n", action, GetLastError());
    return 1;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    wchar_t hosted[16]{};
    if (GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT", hosted, std::size(hosted)) != 13 ||
        std::wstring_view(hosted) != L"github-hosted") return 3;
    const auto station = object_name(GetProcessWindowStation());
    const auto thread_desktop = object_name(GetThreadDesktop(GetCurrentThreadId()));
    const Desktop original{OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP)};
    if (!original.value) return failure("Open the input desktop");
    if (_wcsicmp(station.c_str(), L"WinSta0") || _wcsicmp(thread_desktop.c_str(), L"Default") ||
        _wcsicmp(object_name(original.value).c_str(), L"Default")) {
        std::fprintf(stderr, "The runner must start on the Default input desktop in WinSta0.\n");
        return 4;
    }
    const auto name = L"WSnipTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(GetTickCount64());
    const Desktop clean{CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_SWITCHDESKTOP, nullptr)};
    if (!clean.value) return failure("Create the test desktop");

    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const Handle log{CreateFileW(L"foreground-tests.log", GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    const Handle input{CreateFileW(L"NUL", GENERIC_READ, 0, &inherit, OPEN_EXISTING, 0, nullptr)};
    if (!log || !input) return failure("Open the test log and input");

    RestoreDesktop restore;
    const Handle job{CreateJobObjectW(nullptr, nullptr)};
    if (!job) return failure("Create the test job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limit, sizeof(limit)))
        return failure("Guard the lifetime of the test processes");

    auto desktop = station + L"\\" + name;
    auto command = quote_argument(argv[1]);
    for (int i = 2; i < argc; ++i) {
        command += L' ';
        command += quote_argument(argv[i]);
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = desktop.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input.value;
    startup.hStdOutput = startup.hStdError = log.value;
    if (!SwitchDesktop(clean.value)) return failure("Activate the test desktop");
    restore.original = original.value;
    std::printf("Activated isolated desktop %ls\n", desktop.c_str());
    std::fflush(stdout);

    PROCESS_INFORMATION proc{};
    if (!CreateProcessW(argv[1], command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &proc)) return failure("Start the foreground tests");
    const Handle process{proc.hProcess}, thread{proc.hThread};
    if (!AssignProcessToJobObject(job.value, process.value)) {
        const auto error = GetLastError();
        TerminateProcess(process.value, 1);
        SetLastError(error);
        return failure("Assign the foreground tests to the test job");
    }
    if (ResumeThread(thread.value) == DWORD(-1)) return failure("Resume the foreground tests");
    const auto wait = WaitForSingleObject(process.value, 18 * 60 * 1000);
    if (wait == WAIT_TIMEOUT) {
        std::fprintf(stderr, "The foreground tests timed out.\n");
        return 5;
    }
    DWORD result{};
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process.value, &result)) return failure("Read the foreground tests exit code");
    return static_cast<int>(result);
}
