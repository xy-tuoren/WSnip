#include "win/recording_process.hpp"

#include "win/recording_channel.hpp"
#include "win/graphics_capture.hpp"
#include "win/worker_process.hpp"

#include <cstring>

namespace wsnip::win {
namespace {
using namespace recording_channel;
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using View = std::unique_ptr<Shared, decltype([](Shared* view) { UnmapViewOfFile(view); })>;

std::filesystem::path recording_staging_path() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) return {};
    wchar_t name[39]{};
    if (!StringFromGUID2(id, name, static_cast<int>(std::size(name)))) return {};
    std::error_code error;
    const auto folder = std::filesystem::temp_directory_path(error);
    if (error || !folder.is_absolute()) return {};
    return folder / (std::wstring(L"WSnip-record-") + name);
}

Image receive_frame(HANDLE child, HANDLE remote_frame, Point size) {
    if (size.x <= 0 || size.y <= 0 || !capture_pixel_count({0, 0, size.x, size.y})) return {};
    HANDLE local{};
    if (!DuplicateHandle(child, remote_frame, GetCurrentProcess(), &local, FILE_MAP_READ, FALSE, 0)) return {};
    const Handle mapping(local);
    using Pixels = std::unique_ptr<void, decltype([](void* view) { UnmapViewOfFile(view); })>;
    const auto bytes = static_cast<size_t>(size.x) * size.y * sizeof(uint32_t);
    const Pixels view(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, bytes));
    if (!view) return {};
    Image image(size.x, size.y);
    std::memcpy(image.pixels().data(), view.get(), bytes);
    return image;
}
}

struct RecordingProcess::Running {
    std::array<std::filesystem::path, 4> files;
    const std::filesystem::path* clipboard_file{};
    Handle requested;
    Handle replied;
    View view;
    WorkerProcess child;
    HWND tray{};
    HWND window{};
    DWORD pid{};
    UINT_PTR ticket{};
    PTP_WAIT exit_wait{};
    bool editing{};
    bool closing{};

    ~Running() {
        if (exit_wait) {
            SetThreadpoolWait(exit_wait, nullptr, nullptr);
            WaitForThreadpoolWaitCallbacks(exit_wait, TRUE);
            CloseThreadpoolWait(exit_wait);
        }
        child.stop(2000);
        for (const auto& file : files) {
            if (!file.empty() && &file != clipboard_file) DeleteFileW(file.c_str());
        }
    }

    static void CALLBACK exited(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
        auto& run = *static_cast<Running*>(context);
        PostMessageW(run.tray, recording_process_done, run.ticket, 0);
    }

    bool owns(HWND target) const {
        DWORD owner{};
        return target && GetWindowThreadProcessId(target, &owner) && owner == pid;
    }
};

RecordingProcess::RecordingProcess() = default;
RecordingProcess::~RecordingProcess() = default;

bool RecordingProcess::start(HWND tray, Rect region, const Preferences& prefs) try {
    if (running_ || !capture_pixel_count(region)) return false;
    auto run = std::make_shared<Running>();
    const auto staging = recording_staging_path();
    if (staging.empty()) return false;
    run->files = {media_path(staging, false, false), media_path(staging, false, true),
                  media_path(staging, true, false), media_path(staging, true, true)};
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Shared), nullptr));
    if (!mapping) return false;
    run->view.reset(static_cast<Shared*>(MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(Shared))));
    run->requested.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
    run->replied.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
    if (!run->view || !run->requested || !run->replied) return false;
    auto& shared = *std::construct_at(run->view.get());
    if (!write_path(shared.staging, staging) || !write_path(shared.folder, prefs.folder)) return false;
    static UINT_PTR next_ticket{}; // Starts run on the tray's window thread.
    run->ticket = ++next_ticket;
    run->tray = tray;
    shared.tray = tray;
    shared.ticket = run->ticket;
    shared.requested = run->requested.get();
    shared.replied = run->replied.get();
    shared.region = region;
    shared.appearance = prefs.appearance;
    shared.surface_style = prefs.surface_style;
    shared.language = prefs.language;
    shared.cursor = prefs.recording_cursor;
    shared.format = prefs.recording_format;
    shared.defaults = prefs.recording_defaults;
    shared.audio_tracks = prefs.recording_audio_tracks;
    run->exit_wait = CreateThreadpoolWait(Running::exited, run.get(), nullptr);
    if (!run->exit_wait) return false;
    HANDLE inherited_handles[]{mapping.get(), shared.requested, shared.replied};
    if (!run->child.start(current_executable(), flag, inherited_handles)) return false;
    run->pid = GetProcessId(run->child.handle());
    AllowSetForegroundWindow(run->pid);
    SetThreadpoolWait(run->exit_wait, run->child.handle(), nullptr);
    running_ = std::move(run);
    return true;
} catch (...) {
    return false;
}

bool RecordingProcess::matches(WPARAM ticket) const { return running_ && running_->ticket == ticket; }
bool RecordingProcess::editing() const { return running_ && running_->editing; }

HRESULT RecordingProcess::result() const {
    DWORD code{};
    if (!running_ || !GetExitCodeProcess(running_->child.handle(), &code)) return E_FAIL;
    if (code == 0) return S_OK;
    const auto status = static_cast<HRESULT>(code);
    return FAILED(status) ? status : E_FAIL;
}

void RecordingProcess::activate(bool focus_only) const {
    if (!running_ || running_->closing || !running_->owns(running_->window)) return;
    AllowSetForegroundWindow(running_->pid);
    PostMessageW(running_->window, recording_channel::activate, focus_only, 0);
}

void RecordingProcess::close() {
    if (!running_) return;
    running_->closing = true;
    if (running_->owns(running_->window)) PostMessageW(running_->window, WM_CLOSE, 0, 0);
}

void RecordingProcess::receive(Preferences& prefs, const std::function<bool(Image)>& pin,
                               const std::function<void(const std::filesystem::path&)>& saved,
                               const std::function<HRESULT(const std::filesystem::path&, bool)>& copy) {
    // COM and dialogs can dispatch messages while handling clipboard output.
    const auto keep_alive = running_;
    auto& run = *keep_alive;
    if (WaitForSingleObject(run.requested.get(), 0) != WAIT_OBJECT_0) return;
    auto& shared = *run.view;
    struct Reply {
        Shared& shared;
        HANDLE event;
        HRESULT status{E_FAIL};
        ~Reply() {
            shared.status = status;
            SetEvent(event);
        }
    } reply{shared, run.replied.get()};
    try {
        switch (shared.request) {
        case Request::FormatChanged:
            if (prefs.remember_recording_format(shared.format)) reply.status = S_OK;
            break;
        case Request::Ready:
        case Request::Editing:
            if (run.owns(shared.window)) {
                run.window = shared.window;
                run.editing = shared.request == Request::Editing;
                reply.status = S_OK;
                if (run.closing) PostMessageW(run.window, WM_CLOSE, 0, 0);
            }
            break;
        case Request::Saved: {
            const auto path = read_path(shared.file);
            if (path.is_absolute()) {
                saved(path);
                reply.status = S_OK;
            }
            break;
        }
        case Request::Copy: {
            auto path = read_path(shared.file);
            const bool gif = path.extension() == L".gif";
            const auto& expected = run.files[(run.editing ? 2 : 0) + (gif ? 1 : 0)];
            if (!run.clipboard_file && path == expected) {
                reply.status = copy(path, gif);
                if (SUCCEEDED(reply.status)) run.clipboard_file = &expected;
            }
            break;
        }
        case Request::Pin: {
            auto image = receive_frame(run.child.handle(), shared.frame, shared.frame_size);
            if (!image.empty() && pin(std::move(image))) reply.status = S_OK;
            break;
        }
        }
    } catch (...) {}
}

} // namespace wsnip::win
