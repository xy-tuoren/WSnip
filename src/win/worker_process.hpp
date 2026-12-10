#pragma once

#include <windows.h>

#include <cstdint>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace wsnip::win {

std::wstring current_executable();
uintptr_t read_inherited_handle(std::wstring_view text);

// The process inherits only the listed handles. The first handle is passed
// on its command line, and closing the job ends the child if it is still running.
class WorkerProcess {
public:
    WorkerProcess() = default;
    ~WorkerProcess();
    WorkerProcess(const WorkerProcess&) = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;

    bool start(const std::wstring& executable, std::wstring_view mode, std::span<HANDLE> handles);
    HANDLE handle() const { return process_; }
    void stop(DWORD wait_ms = 200);

private:
    HANDLE job_{};
    HANDLE process_{};
};

// Returns the worker's exit code, or STILL_ACTIVE if it could not complete before the deadline.
DWORD run_isolated_worker(const std::wstring& executable, std::wstring_view mode, HANDLE mapping,
                          std::stop_token stop, ULONGLONG deadline);

} // namespace wsnip::win
