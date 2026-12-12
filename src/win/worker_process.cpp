#include "win/worker_process.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace wsnip::win {
namespace {
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
}

std::wstring current_executable() {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return {};
    executable.resize(length);
    return executable;
}

uintptr_t read_inherited_handle(std::wstring_view text) {
    uintptr_t result{};
    for (const auto ch : text) {
        if (ch < L'0' || ch > L'9') return 0;
        const auto digit = static_cast<uintptr_t>(ch - L'0');
        if (result > (std::numeric_limits<uintptr_t>::max() - digit) / 10) return 0;
        result = result * 10 + digit;
    }
    return result == std::numeric_limits<uintptr_t>::max() ? 0 : result;
}

WorkerProcess::~WorkerProcess() { stop(); }

void WorkerProcess::stop(DWORD wait_ms) {
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
    if (process_) {
        if (wait_ms) WaitForSingleObject(process_, wait_ms);
        CloseHandle(process_);
        process_ = nullptr;
    }
}

bool WorkerProcess::start(const std::wstring& executable, std::wstring_view mode, std::span<HANDLE> handles) {
    if (process_ || executable.empty() || handles.empty()) return false;
    auto command = L"\"" + executable + L"\" " + std::wstring(mode) + L" " +
        std::to_wstring(reinterpret_cast<uintptr_t>(handles.front()));

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;

    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
    if (!bytes) return false;
    std::vector<std::byte> storage(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 2, 0, &bytes)) return false;
    struct Attributes {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~Attributes() { DeleteProcThreadAttributeList(list); }
    } attributes{startup.lpAttributeList};
    auto job_handle = job.get();
    if (!UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles.data(), handles.size_bytes(), nullptr, nullptr) ||
        !UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                   &job_handle, sizeof(job_handle), nullptr, nullptr)) return false;

    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &child)) return false;
    CloseHandle(child.hThread);
    job_ = job.release();
    process_ = child.hProcess;
    return true;
}

DWORD run_isolated_worker(const std::wstring& executable, std::wstring_view mode, HANDLE mapping,
                          std::stop_token stop, ULONGLONG deadline) {
    if (stop.stop_requested() || GetTickCount64() >= deadline) return STILL_ACTIVE;
    const Handle canceled(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!canceled) return STILL_ACTIVE;
    const std::stop_callback cancel(stop, [event = canceled.get()] { SetEvent(event); });
    WorkerProcess child;
    if (!child.start(executable, mode, std::span(&mapping, 1))) return STILL_ACTIVE;
    const HANDLE waits[]{canceled.get(), child.handle()};
    const auto now = GetTickCount64();
    const auto remaining = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
    const auto result = WaitForMultipleObjects(2, waits, FALSE, remaining);
    if (result != WAIT_OBJECT_0 + 1) {
        // The job terminates its child on close. Once the caller's budget
        // has expired, do not add the normal shutdown wait to that budget.
        if (result == WAIT_TIMEOUT) child.stop(0);
        return STILL_ACTIVE;
    }
    DWORD code{};
    return !stop.stop_requested() && GetExitCodeProcess(child.handle(), &code) ? code : STILL_ACTIVE;
}

} // namespace wsnip::win
