#include "win/image_clipboard.hpp"
#include "core/clipboard_path.hpp"
#include "win/clipboard_target.hpp"

#include <shlobj.h>
#include <atomic>
#include <memory>
#include <new>

namespace wsnip::win {
namespace {
enum FormatSlot { Png, DibV5, Dib, Bitmap, FileDescriptor, FileContents, DropEffect, ImageFormatCount, Path = ImageFormatCount,
                  HistoryPolicy, CloudPolicy, FormatCount };
constexpr UINT refresh_clipboard_target = WM_APP + 14;
constexpr UINT clipboard_target_ready = WM_APP + 15;
constexpr UINT_PTR settle_foreground_timer = 14;
constexpr UINT_PTR retry_projection_timer = 15;
thread_local CaptureClipboard* active_watcher{};
std::atomic<WPARAM> next_probe{};

struct ClipboardBacking {
    ClipboardBacking(std::shared_ptr<const Image> pixels, std::wstring pattern)
        : image(std::move(pixels)), filename_template(std::move(pattern)) {
        const auto name = default_image_path({}, *image, ImageFormat::PNG, filename_template).filename().wstring();
        descriptor_name = name.empty() ? L"WSnip.png" : name;
    }

    ~ClipboardBacking() { remove_path(); }

    void remove_path() const {
        if (!file.empty()) DeleteFileW(file.c_str());
        if (!directory.empty()) RemoveDirectoryW(directory.c_str());
    }

    void retire() {
        retired = true;
        remove_path();
    }

    bool materialize_path() {
        if (retired) return false;
        if (!file.empty() && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        if (directory.empty()) {
            wchar_t temp[MAX_PATH + 1]{};
            const DWORD size = GetTempPathW(static_cast<DWORD>(std::size(temp)), temp);
            if (!size || size >= std::size(temp)) return false;
            GUID id{};
            wchar_t serial[40]{};
            if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, serial, static_cast<int>(std::size(serial)))) return false;
            auto candidate = std::filesystem::path(temp) / (std::wstring(L"WSnipClipboard-") + std::wstring(serial + 1, 36));
            if (!CreateDirectoryW(candidate.c_str(), nullptr)) return false;
            directory = std::move(candidate);
        }
        const auto leaf = filename_template.empty() ? std::wstring(L"WSnip.png") : descriptor_name;
        file = directory / leaf;
        return save_image(*image, ImageFormat::PNG, file, ExistingImage::Replace);
    }

    ClipboardPng png_for_paste() {
        // Every consumer may mutate its medium. Only small PNGs get a
        // private copy for repeat requests.
        constexpr size_t cache_limit = 8 * 1024 * 1024;
        auto duplicate = [](const ClipboardPng& source) -> ClipboardPng {
            const auto* data = GlobalLock(source.memory.get());
            if (!data) return {};
            auto bytes = clipboard_memory(data, source.length);
            GlobalUnlock(source.memory.get());
            return {std::move(bytes), source.length};
        };
        if (cached_png.memory) return duplicate(cached_png);
        auto result = render_clipboard_png(*image);
        if (result.memory && result.length <= cache_limit) cached_png = duplicate(result);
        return result;
    }

    std::shared_ptr<const Image> image;
    std::wstring filename_template;
    std::wstring descriptor_name;
    ClipboardPng cached_png;
    std::filesystem::path directory;
    std::filesystem::path file;
    bool retired{};
};

struct FocusProbe {
    HWND notify;
    HWND foreground;
    DWORD process;
    WPARAM serial;
};

void CALLBACK probe_focus(PTP_CALLBACK_INSTANCE, void* context) {
    const auto work = std::unique_ptr<FocusProbe>(static_cast<FocusProbe*>(context));
    const bool terminal = focused_terminal_input(work->foreground, work->process);
    PostMessageW(work->notify, clipboard_target_ready, work->serial, terminal);
}

class ClipboardImageData final : public IDataObject {
public:
    ClipboardImageData(std::shared_ptr<ClipboardBacking> backing, std::array<FORMATETC, FormatCount> formats, bool with_path)
        : backing_(std::move(backing)), formats_(formats), count_(with_path ? FormatCount : ImageFormatCount) {
        wcsncpy_s(file_.cFileName, std::size(file_.cFileName), backing_->descriptor_name.c_str(), _TRUNCATE);
        file_.dwFlags = static_cast<DWORD>(FD_UNICODE | FD_ATTRIBUTES | FD_WRITESTIME);
        file_.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        GetSystemTimeAsFileTime(&file_.ftLastWriteTime);
    }

    const auto& backing() const { return backing_; }
    bool has_path() const { return count_ == FormatCount; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDataObject) return E_NOINTERFACE;
        *object = static_cast<IDataObject*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* request) override {
        if (!request) return E_POINTER;
        if (request->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        const auto available = std::span(formats_).first(count_);
        const auto format = std::ranges::find(available, request->cfFormat, &FORMATETC::cfFormat);
        if (format == available.end()) return DV_E_FORMATETC;
        if (!(request->tymed & format->tymed)) return DV_E_TYMED;
        if (request->lindex != format->lindex && !(format->lindex == 0 && request->lindex == -1)) return DV_E_LINDEX;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* request, STGMEDIUM* medium) override {
        if (!medium) return E_POINTER;
        *medium = {};
        const auto validation = QueryGetData(request);
        if (FAILED(validation)) return validation;
        const auto format = request->cfFormat;
        ClipboardMemory storage;
        if (format == formats_[DibV5].cfFormat) storage = encode_clipboard_dib(*backing_->image);
        else if (format == formats_[Dib].cfFormat) storage = encode_clipboard_dib_classic(*backing_->image);
        else if (format == formats_[Bitmap].cfFormat) {
            const HBITMAP bitmap = create_clipboard_bitmap(*backing_->image);
            if (!bitmap) return E_OUTOFMEMORY;
            medium->tymed = TYMED_GDI;
            medium->hBitmap = bitmap;
            return S_OK;
        }
        else if (format == formats_[FileDescriptor].cfFormat) {
            FILEGROUPDESCRIPTORW group{};
            group.cItems = 1;
            group.fgd[0] = file_;
            storage = clipboard_memory(&group, sizeof(group));
        } else if (format == formats_[DropEffect].cfFormat) {
            const DWORD effect = DROPEFFECT_COPY;
            storage = clipboard_memory(&effect, sizeof(effect));
        } else if (format == CF_UNICODETEXT) {
            try {
                if (!backing_->materialize_path()) return E_FAIL;
                const auto path = format_terminal_clipboard_path(backing_->file.native());
                storage = clipboard_memory(path.c_str(), (path.size() + 1) * sizeof(wchar_t));
            } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        } else if (has_path() && (format == formats_[HistoryPolicy].cfFormat || format == formats_[CloudPolicy].cfFormat)) {
            const DWORD disabled{};
            storage = clipboard_memory(&disabled, sizeof(disabled));
        } else {
            auto png = backing_->png_for_paste();
            if (!png.memory) return backing_->cached_png.memory ? E_OUTOFMEMORY : E_FAIL;
            if (format == formats_[FileContents].cfFormat && (request->tymed & TYMED_ISTREAM)) {
                const bool rounded = GlobalSize(png.memory.get()) != png.length;
                ComPtr<IStream> stream;
                const auto status = CreateStreamOnHGlobal(png.memory.get(), TRUE, &stream);
                if (FAILED(status)) return status;
                png.memory.release(); // the stream owns this consumer's copy
                if (rounded) {
                    ULARGE_INTEGER length{};
                    length.QuadPart = png.length;
                    const auto resized = stream->SetSize(length);
                    if (FAILED(resized)) return resized;
                }
                medium->tymed = TYMED_ISTREAM;
                medium->pstm = stream.Detach();
                return S_OK;
            }
            storage = std::move(png.memory);
        }
        if (!storage) return E_OUTOFMEMORY;
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = storage.release();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(count_), formats_.data(), out);
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return DATA_E_FORMATETC; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (!out) return E_POINTER;
        out->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::atomic<ULONG> references_{1};
    std::shared_ptr<ClipboardBacking> backing_;
    std::array<FORMATETC, FormatCount> formats_;
    size_t count_;
    FILEDESCRIPTORW file_{};
};

HRESULT make_offer(std::shared_ptr<ClipboardBacking> backing, bool with_path, ComPtr<IDataObject>& object) {
    const auto png = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"PNG"));
    const auto group = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
    const auto files = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
    const auto effect = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    if (!png || !group || !files || !effect) return E_FAIL;
    const auto history = with_path ? RegisterClipboardFormatW(L"CanIncludeInClipboardHistory") : 0;
    const auto cloud = with_path ? RegisterClipboardFormatW(L"CanUploadToCloudClipboard") : 0;
    if (with_path && (!history || !cloud)) return E_FAIL;
    const std::array<FORMATETC, FormatCount> formats{{
        {png, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CF_DIBV5, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CF_DIB, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CF_BITMAP, nullptr, DVASPECT_CONTENT, -1, TYMED_GDI},
        {group, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {files, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL | TYMED_ISTREAM},
        {effect, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {static_cast<CLIPFORMAT>(history), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {static_cast<CLIPFORMAT>(cloud), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
    }};
    try {
        object.Attach(new ClipboardImageData(std::move(backing), formats, with_path));
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
    return S_OK;
}

HRESULT make_offer(std::shared_ptr<const Image> image, std::wstring_view filename_template, bool with_path, ComPtr<IDataObject>& object) {
    if (!image || image->empty()) return E_INVALIDARG;
    try {
        return make_offer(std::make_shared<ClipboardBacking>(std::move(image), std::wstring(filename_template)), with_path, object);
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
}

void retire_offer(IDataObject* offer) {
    if (offer) static_cast<ClipboardImageData*>(offer)->backing()->retire();
}

} // namespace

HRESULT make_image_clipboard_data(std::shared_ptr<const Image> image, ComPtr<IDataObject>& object,
                                  std::wstring_view filename_template) {
    return make_offer(std::move(image), filename_template, false, object);
}

void CaptureClipboard::open(HWND owner, bool adaptive) {
    owner_ = owner;
    adaptive_ = adaptive;
    listening_ = AddClipboardFormatListener(owner) != FALSE;
}

bool CaptureClipboard::copy(HWND owner, std::shared_ptr<const Image> image, uint64_t* ticket, Copy mode) {
    if (!image || image->empty()) return false;
    const bool forced = mode == Copy::WithPath;
    const auto foreground = GetForegroundWindow();
    DWORD process{};
    GetWindowThreadProcessId(foreground, &process);
    const bool with_path = forced || (adaptive_ && clipboard_target(foreground, process) == ClipboardTarget::Terminal);
    ComPtr<IDataObject> offer;
    HRESULT status = E_FAIL;
    if (listening_ && SUCCEEDED(make_offer(image, filename_template_, with_path, offer))) {
        const auto revision = GetClipboardSequenceNumber();
        status = OleSetClipboard(offer.Get());
        if (status == CLIPBRD_E_CANT_OPEN) {
            const ClipboardRetry retry;
            do {
                if (!retry.pause() || !ClipboardRetry::unchanged(revision)) return false;
                status = OleSetClipboard(offer.Get());
            } while (status == CLIPBRD_E_CANT_OPEN);
        }
    }
    if (SUCCEEDED(status)) {
        stop_watching();
        retire_offer(current_.Get());
        current_ = std::move(offer);
        eager_sequence_ = 0;
        forced_path_ = forced;
        watch_foreground();
    } else {
        if (forced || !copy_image(owner, *image)) return false;
        stop_watching();
        retire_offer(current_.Get());
        current_.Reset();
        eager_sequence_ = GetClipboardSequenceNumber();
    }
    ++ticket_;
    if (ticket) *ticket = ticket_;
    return true;
}

std::shared_ptr<const Image> CaptureClipboard::owned_image() const {
    // A paste can precede WM_CLIPBOARDUPDATE. Ask OLE about the exact offer
    // before reusing its pixels, including after a terminal format change.
    const auto offer = current_;
    if (!offer || OleIsCurrentClipboard(offer.Get()) != S_OK || current_.Get() != offer.Get()) return {};
    return static_cast<const ClipboardImageData*>(offer.Get())->backing()->image;
}

std::shared_ptr<const Image> CaptureClipboard::paste(HWND owner) const {
    if (auto image = owned_image()) return image;
    auto image = paste_image(owner);
    if (image.empty()) return {};
    return std::make_shared<const Image>(std::move(image));
}

std::shared_ptr<const Image> CaptureClipboard::snapshot(HWND owner, uint64_t ticket) const {
    if (!ticket || ticket_ != ticket) return {};
    if (current_) return owned_image();
    if (!eager_sequence_ || GetClipboardSequenceNumber() != eager_sequence_) return {};
    auto image = paste_image(owner);
    if (image.empty() || GetClipboardSequenceNumber() != eager_sequence_) return {};
    return std::make_shared<const Image>(std::move(image));
}

void CaptureClipboard::changed() {
    if (current_ && OleIsCurrentClipboard(current_.Get()) == S_FALSE) {
        stop_watching();
        retire_offer(current_.Get());
        current_.Reset();
        forced_path_ = false;
    }
}

void CaptureClipboard::set_adaptive(bool enabled) {
    if (adaptive_ == enabled) return;
    adaptive_ = enabled;
    if (enabled) watch_foreground();
    else {
        stop_watching();
        if (!forced_path_) request_projection(false);
    }
}

void CaptureClipboard::set_filename_template(std::wstring pattern) {
    filename_template_ = std::move(pattern);
}

bool CaptureClipboard::message(UINT message, WPARAM parameter, LPARAM value) {
    switch (message) {
    case WM_CLIPBOARDUPDATE: changed(); return true;
    case refresh_clipboard_target:
        refresh_posted_ = false;
        refresh_focus();
        return true;
    case WM_TIMER:
        if (parameter == settle_foreground_timer) {
            KillTimer(owner_, settle_foreground_timer);
            refresh_focus();
            return true;
        }
        if (parameter == retry_projection_timer) {
            KillTimer(owner_, retry_projection_timer);
            if (projection_retries_ && projection_revision_ == focus_revision_) retry_projection();
            return true;
        }
        return false;
    case clipboard_target_ready:
        if (parameter != probe_) return true;
        probe_ = 0;
        if (!foreground_hook_) return true;
        if (probe_revision_ == focus_revision_ && probed_window_ == GetForegroundWindow()) request_projection(value != 0);
        else post_refresh();
        return true;
    default: return false;
    }
}

void CALLBACK CaptureClipboard::focus_event(HWINEVENTHOOK hook, DWORD event, HWND window, LONG, LONG, DWORD, DWORD) {
    auto* watcher = active_watcher;
    if (!watcher || !window) return;
    if (event == EVENT_OBJECT_FOCUS) {
        if (hook != watcher->editor_hook_ || GetAncestor(window, GA_ROOT) != GetForegroundWindow()) return;
    } else {
        if (hook != watcher->foreground_hook_) return;
        watcher->announced_foreground_ = window;
        watcher->foreground_retries_ = 3;
    }
    ++watcher->focus_revision_;
    watcher->post_refresh();
}

void CaptureClipboard::post_refresh() {
    if (foreground_hook_ && !refresh_posted_)
        refresh_posted_ = PostMessageW(owner_, refresh_clipboard_target, 0, 0) != FALSE;
}

void CaptureClipboard::watch_foreground() {
    if (!adaptive_ || forced_path_ || !current_ || foreground_hook_ || active_watcher) return;
    if (OleIsCurrentClipboard(current_.Get()) != S_OK) { changed(); return; }
    foreground_hook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, focus_event,
                                      0, 0, WINEVENT_OUTOFCONTEXT);
    if (foreground_hook_) {
        active_watcher = this;
        post_refresh();
    }
}

void CaptureClipboard::watch_editor(DWORD process) {
    if (editor_process_ == process) return;
    if (editor_hook_) UnhookWinEvent(editor_hook_);
    editor_process_ = process;
    editor_hook_ = process ? SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr, focus_event,
                                            process, 0, WINEVENT_OUTOFCONTEXT) : nullptr;
}

void CaptureClipboard::stop_watching() {
    watch_editor(0);
    if (foreground_hook_) UnhookWinEvent(foreground_hook_);
    foreground_hook_ = nullptr;
    if (owner_) {
        KillTimer(owner_, settle_foreground_timer);
        KillTimer(owner_, retry_projection_timer);
    }
    announced_foreground_ = nullptr;
    foreground_retries_ = 0;
    projection_retries_ = 0;
    if (active_watcher == this) active_watcher = nullptr;
    ++focus_revision_;
}

void CaptureClipboard::refresh_focus() {
    if (!foreground_hook_ || !current_) return;
    if (OleIsCurrentClipboard(current_.Get()) != S_OK) { changed(); return; }
    const auto foreground = GetForegroundWindow();
    if (announced_foreground_ && foreground != announced_foreground_ && foreground_retries_) {
        // The WinEvent can arrive before the recipient's input queue activates.
        --foreground_retries_;
        request_projection(false);
        if (SetTimer(owner_, settle_foreground_timer, 24, nullptr)) return;
    }
    announced_foreground_ = nullptr;
    KillTimer(owner_, settle_foreground_timer);
    DWORD process{};
    GetWindowThreadProcessId(foreground, &process);
    const auto target = clipboard_target(foreground, process);
    watch_editor(target == ClipboardTarget::Editor ? process : 0);
    // Withdraw text as soon as an editor focus change is observed. A stale or
    // inaccessible UI Automation provider can only leave the image formats.
    request_projection(target == ClipboardTarget::Terminal);
    if (target != ClipboardTarget::Editor || !current_ || probe_) return;
    const auto serial = ++next_probe;
    auto* work = new(std::nothrow) FocusProbe{owner_, foreground, process, serial};
    if (!work) return;
    if (!TrySubmitThreadpoolCallback(probe_focus, work, nullptr)) { delete work; return; }
    probed_window_ = foreground;
    probe_revision_ = focus_revision_;
    probe_ = serial;
}

void CaptureClipboard::request_projection(bool with_path) {
    requested_path_ = with_path;
    projection_revision_ = focus_revision_;
    projection_retries_ = 5;
    retry_projection();
}

void CaptureClipboard::retry_projection() {
    if (project(requested_path_) || !current_) {
        projection_retries_ = 0;
        KillTimer(owner_, retry_projection_timer);
    } else if (--projection_retries_) {
        SetTimer(owner_, retry_projection_timer, 35, nullptr);
    }
}

bool CaptureClipboard::project(bool with_path) {
    if (!current_) return false;
    const auto* previous = static_cast<const ClipboardImageData*>(current_.Get());
    if (previous->has_path() == with_path) return true;
    const auto sequence = GetClipboardSequenceNumber();
    ComPtr<IDataObject> offer;
    if (FAILED(make_offer(previous->backing(), with_path, offer))) return false;
    if (OleIsCurrentClipboard(current_.Get()) != S_OK) {
        changed();
        return false;
    }
    // Lock the clipboard using the OLE window in this STA. A new copy from
    // another process cannot land between the ownership check and replacement.
    const auto clipboard_window = GetClipboardOwner();
    if (!clipboard_window || GetWindowThreadProcessId(clipboard_window, nullptr) != GetCurrentThreadId() ||
        !OpenClipboard(clipboard_window)) return false;
    const bool still_ours = GetClipboardOwner() == clipboard_window && GetClipboardSequenceNumber() == sequence &&
                            OleIsCurrentClipboard(current_.Get()) == S_OK;
    const auto status = still_ours ? OleSetClipboard(offer.Get()) : E_ABORT;
    CloseClipboard();
    if (FAILED(status)) return false;
    current_ = std::move(offer);
    return true;
}

void CaptureClipboard::close(HWND owner) {
    stop_watching();
    if (listening_) RemoveClipboardFormatListener(owner);
    listening_ = false;
    // Persist the image at exit without leaving a path to a deleted PNG.
    if (project(false) && current_ && OleIsCurrentClipboard(current_.Get()) == S_OK) OleFlushClipboard();
    retire_offer(current_.Get());
    current_.Reset();
    eager_sequence_ = 0;
    owner_ = nullptr;
}

} // namespace wsnip::win
