#include "win/window_capture_frame.hpp"

#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace wsnip::win {
namespace {

constexpr std::wstring_view worker_flag = L"--window-capture-worker";
constexpr DWORD capture_timeout_ms = 1500;

using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using View = std::unique_ptr<std::byte, decltype([](std::byte* base) { UnmapViewOfFile(base); })>;

struct SharedCapture {
    WindowCaptureTarget target;
    size_t capacity{};
    Rect bounds;
};

uintptr_t read_handle(std::wstring_view argument) {
    uintptr_t result{};
    for (const auto ch : argument) {
        if (ch < L'0' || ch > L'9') return 0;
        const auto digit = static_cast<uintptr_t>(ch - L'0');
        if (result > (std::numeric_limits<uintptr_t>::max() - digit) / 10) return 0;
        result = result * 10 + digit;
    }
    return result;
}

View map_capture(HANDLE mapping, size_t bytes = 0) {
    return View(static_cast<std::byte*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, bytes)));
}

bool capture_in_child(HANDLE mapping, HANDLE canceled, std::stop_token stop) {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return false;
    executable.resize(length);
    auto command = L"\"" + executable + L"\" ";
    command += worker_flag;
    command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(mapping));

    // Closing the job also ends a stalled capture or one whose parent exits.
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
    if (!UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &mapping, sizeof(mapping), nullptr, nullptr) ||
        !UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_handle, sizeof(job_handle), nullptr, nullptr) ||
        stop.stop_requested()) return false;

    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo, &child)) return false;
    CloseHandle(child.hThread);
    const Handle process(child.hProcess);
    const HANDLE waits[]{canceled, process.get()};
    if (WaitForMultipleObjects(2, waits, FALSE, capture_timeout_ms) != WAIT_OBJECT_0 + 1) {
        job.reset();
        WaitForSingleObject(process.get(), 200);
        return false;
    }
    DWORD code{};
    return !stop.stop_requested() && GetExitCodeProcess(process.get(), &code) && code == 0;
}

} // namespace

std::optional<IsolatedWindow> capture_isolated_window(WindowCaptureTarget target, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    const auto capacity = window_capture_detail::frame_capacity(target);
    if (!capacity) return {};
    const auto bytes = sizeof(SharedCapture) + capacity * sizeof(uint32_t);
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inheritable, PAGE_READWRITE,
                                             0, static_cast<DWORD>(bytes), nullptr));
    if (!mapping) return {};
    const auto view = map_capture(mapping.get(), bytes);
    const Handle canceled(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!view || !canceled) return {};

    SharedCapture transfer{target, capacity, {}};
    std::memcpy(view.get(), &transfer, sizeof(transfer));
    const std::stop_callback cancel(stop, [event = canceled.get()] { SetEvent(event); });
    // CreateForWindow can retain one compositor handle per capture in its process.
    if (!capture_in_child(mapping.get(), canceled.get(), stop)) return {};

    std::memcpy(&transfer, view.get(), sizeof(transfer));
    const auto count = window_capture_detail::pixel_count(transfer.bounds);
    if (!count || count > capacity || stop.stop_requested()) return {};
    Image image(transfer.bounds.width(), transfer.bounds.height(), 0);
    std::memcpy(image.pixels().data(), view.get() + sizeof(transfer), count * sizeof(uint32_t));
    if (stop.stop_requested()) return {};
    return IsolatedWindow{std::move(image), transfer.bounds};
}

std::optional<int> run_window_capture_worker(std::wstring_view command_line) noexcept {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != worker_flag) return {};
    if (separator == std::wstring_view::npos) return 1;
    try {
        const auto value = read_handle(command_line.substr(separator + 1));
        if (!value || value == std::numeric_limits<uintptr_t>::max()) return 1;
        const auto mapping = reinterpret_cast<HANDLE>(value);
        const auto view = map_capture(mapping);
        if (!view) return 1;
        CloseHandle(mapping); // The mapped view keeps the section alive.
        MEMORY_BASIC_INFORMATION memory{};
        if (!VirtualQuery(view.get(), &memory, sizeof(memory)) || memory.RegionSize < sizeof(SharedCapture)) return 1;
        SharedCapture transfer{};
        std::memcpy(&transfer, view.get(), sizeof(transfer));
        if (!transfer.capacity || transfer.capacity > Image::max_pixels ||
            transfer.capacity > (memory.RegionSize - sizeof(transfer)) / sizeof(uint32_t)) return 1;

        const auto bounds = window_capture_detail::read_window_frame(transfer.target,
            {view.get() + sizeof(transfer), transfer.capacity * sizeof(uint32_t)});
        if (!bounds) return 1;
        transfer.bounds = *bounds;
        std::memcpy(view.get(), &transfer, sizeof(transfer));
        return 0;
    } catch (...) {
        return 1;
    }
}

} // namespace wsnip::win
