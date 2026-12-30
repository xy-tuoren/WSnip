#include "win/recording_process.hpp"

#include "win/clip_editor.hpp"
#include "win/messages.hpp"
#include "win/recording_channel.hpp"
#include "win/recording_session.hpp"
#include "win/graphics_capture.hpp"
#include "win/worker_process.hpp"

#include <commctrl.h>
#include <cstring>
#include <cwchar>

namespace wsnip::win {
namespace {
using namespace recording_channel;
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using View = std::unique_ptr<void, decltype([](void* view) { UnmapViewOfFile(view); })>;

class RecordingHost {
public:
    explicit RecordingHost(Shared& shared)
        : shared_(shared), staging_(read_path(shared.staging)) {
        prefs_.appearance = shared.appearance;
        prefs_.surface_style = shared.surface_style;
        prefs_.language = shared.language;
        prefs_.recording_cursor = shared.cursor;
        prefs_.recording_format = shared.format;
        prefs_.recording_defaults = shared.defaults;
        prefs_.recording_audio_tracks = shared.audio_tracks;
        prefs_.folder = read_path(shared.folder);
    }

    ~RecordingHost() {
        editor_.reset();
        session_.reset();
        if (window_) DestroyWindow(window_);
    }

    int run() {
        if (!shared_.tray || !shared_.requested || !shared_.replied || !staging_.is_absolute() ||
            !capture_pixel_count(shared_.region)) return E_INVALIDARG;
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&controls);
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"WSnip.RecordingHost";
        cls.lpfnWndProc = dispatch;
        if (!RegisterClassW(&cls)) return E_FAIL;
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"WSnip", WS_POPUP,
                                  0, 0, 0, 0, nullptr, nullptr, cls.hInstance, this);
        if (!window_) return E_FAIL;
        session_ = std::make_unique<RecordingSession>(window_, shared_.region, prefs_, staging_, [this](RecordingFormat value) {
            shared_.format = value;
            return SUCCEEDED(send(Request::FormatChanged));
        });
        if (!session_->open()) {
            report(L"无法打开录屏操作栏。", L"Couldn't open the recording controls.");
            return 0;
        }
        shared_.window = window_;
        if (FAILED(send(Request::Ready))) return E_FAIL;
        MSG msg{};
        int status;
        while ((status = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
            if (session_ && session_->route(msg)) continue;
            if (editor_ && editor_->route(msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return status < 0 ? E_FAIL : static_cast<int>(msg.wParam);
    }

private:
    HWND window_{};
    Shared& shared_;
    std::filesystem::path staging_;
    Preferences prefs_;
    std::unique_ptr<RecordingSession> session_;
    std::unique_ptr<ClipEditor> editor_;
    bool closing_{};

    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE) {
            auto* host = static_cast<RecordingHost*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host));
        }
        const auto host = reinterpret_cast<RecordingHost*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!host) return DefWindowProcW(window, message, wp, lp);
        try {
            switch (message) {
            case WM_CLOSE:
                host->close();
                return 0;
            case recording_channel::activate:
                host->activate(wp != 0);
                return 0;
            case recording_done:
                if (host->session_ && host->session_->window() == reinterpret_cast<HWND>(lp)) host->finish_recording();
                return 0;
            case clip_editor_done:
                if (host->editor_ && host->editor_->window() == reinterpret_cast<HWND>(lp)) {
                    host->editor_.reset();
                    PostQuitMessage(0);
                }
                return 0;
            }
        } catch (...) {
            PostQuitMessage(E_FAIL);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    HRESULT send(Request request) {
        shared_.request = request;
        if (!SetEvent(shared_.requested) || !PostMessageW(shared_.tray, recording_process_request, shared_.ticket, 0) ||
            WaitForSingleObject(shared_.replied, INFINITE) != WAIT_OBJECT_0) return E_FAIL;
        return shared_.status;
    }

    HRESULT send_path(Request request, const std::filesystem::path& path) {
        return write_path(shared_.file, path) ? send(request) : HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    }

    void pin_frame(const Image& frame) {
        if (frame.empty()) return;
        const auto bytes = frame.pixels().size_bytes();
        const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(bytes), nullptr));
        const View view(mapping ? MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, bytes) : nullptr);
        if (view) {
            std::memcpy(view.get(), frame.pixels().data(), bytes);
            shared_.frame = mapping.get();
            shared_.frame_size = {frame.width(), frame.height()};
            if (SUCCEEDED(send(Request::Pin))) return;
        }
        MessageBoxW(editor_->window(), prefs_.label(L"无法贴出当前帧。", L"Couldn't pin the current frame."), L"WSnip", MB_OK | MB_ICONWARNING);
    }

    void report(const wchar_t* zh, const wchar_t* en) {
        MessageBoxW(window_, prefs_.label(zh, en), L"WSnip", MB_OK | MB_ICONWARNING);
    }

    void close() {
        if (closing_) return;
        closing_ = true;
        EndMenu();
        HWND target = editor_ ? editor_->window() : session_ ? session_->window() : nullptr;
        const auto close_popup = [](HWND owner) {
            if (!owner) return;
            const auto dialog = GetLastActivePopup(owner);
            if (dialog != owner && IsWindowVisible(dialog)) PostMessageW(dialog, WM_CLOSE, 0, 0);
        };
        close_popup(window_);
        close_popup(target);
        if (target) PostMessageW(target, WM_CLOSE, 0, 0);
    }

    void activate(bool focus_only) {
        if (closing_) return;
        if (editor_) editor_->focus();
        else if (session_) {
            if (const auto dialog = GetLastActivePopup(window_); dialog != window_ && IsWindowVisible(dialog)) {
                SetForegroundWindow(dialog);
            } else if (focus_only) session_->focus_controls();
            else session_->invoke();
        }
    }

    void finish_recording() {
        const auto status = session_->status();
        if (closing_ || status != S_OK) {
            session_.reset();
            PostQuitMessage(!closing_ && FAILED(status) ? status : 0);
            return;
        }
        if (session_->output() == RecordingSession::Output::Edit) {
            auto editor = std::make_unique<ClipEditor>(window_, session_->temporary(), session_->format(), prefs_, staging_,
                [this](Image frame) { pin_frame(frame); },
                [this](const std::filesystem::path& path) { send_path(Request::Saved, path); },
                [this](const std::filesystem::path& path) { return send_path(Request::Copy, path); });
            if (editor->open()) {
                session_->release_file();
                editor->adopt_source();
                session_.reset();
                editor_ = std::move(editor);
                if (FAILED(send(Request::Editing))) PostQuitMessage(E_FAIL);
                return;
            }
        }
        if (session_->output() == RecordingSession::Output::Copy) {
            if (SUCCEEDED(send_path(Request::Copy, session_->temporary()))) {
                session_->release_file();
                session_.reset();
                PostQuitMessage(0);
                return;
            }
            report(L"写入剪贴板失败。请选择保存位置。", L"Couldn't copy the recording. Choose a location to save it.");
        }
        std::filesystem::path saved;
        if (!closing_ && session_->output() == RecordingSession::Output::Save && !session_->quick_save(saved))
            report(L"无法保存到默认目录。请选择其他位置。", L"Couldn't save to the default folder. Choose another location.");
        while (!closing_ && saved.empty()) {
            const bool completed = session_->save_as(window_, saved);
            if (!saved.empty() || closing_) break;
            const auto question = completed ?
                prefs_.label(L"录屏尚未保存。要放弃这段录制吗？", L"The recording is unsaved. Discard it?") :
                prefs_.label(L"保存失败。要放弃录屏吗？选择“否”可重选保存位置。",
                             L"Saving failed. Discard the recording? Choose No to try another location.");
            if (MessageBoxW(window_, question, L"WSnip", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) break;
        }
        session_.reset();
        if (!saved.empty()) send_path(Request::Saved, saved);
        PostQuitMessage(0);
    }
};

} // namespace

std::optional<int> run_recording_process(std::wstring_view command_line) {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != flag) return std::nullopt;
    if (separator == command_line.npos) return E_INVALIDARG;
    try {
        const Handle mapping(reinterpret_cast<HANDLE>(read_inherited_handle(command_line.substr(separator + 1))));
        const View view(mapping ? MapViewOfFile(mapping.get(), FILE_MAP_WRITE, 0, 0, sizeof(Shared)) : nullptr);
        if (!view) return E_INVALIDARG;
        const auto status = OleInitialize(nullptr);
        if (FAILED(status)) return status;
        struct Ole { ~Ole() { OleUninitialize(); } } ole;
        return RecordingHost(*static_cast<Shared*>(view.get())).run();
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

} // namespace wsnip::win
