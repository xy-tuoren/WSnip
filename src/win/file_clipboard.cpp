#include "win/file_clipboard.hpp"

#include <shlobj.h>
#include <shlwapi.h>
#include <atomic>
#include <cwchar>
#include <memory>
#include <new>
#include <utility>

namespace wsnip::win {
namespace {
class CopyDragSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_IDropSource) return E_NOINTERFACE;
        *output = static_cast<IDropSource*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&count_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = static_cast<ULONG>(InterlockedDecrement(&count_));
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
private:
    long count_{1};
};

struct TemporaryFile {
    std::filesystem::path path;
    bool adopted{};
    ~TemporaryFile() { if (adopted) DeleteFileW(path.c_str()); }
};

// The underlying stream holds a file handle. Release it before deleting the
// file and retain the path through any streams a paste target has cloned.
class ClipboardFileStream final : public IStream {
public:
    ClipboardFileStream(std::shared_ptr<TemporaryFile> file, ComPtr<IStream> stream)
        : file_(std::move(file)), stream_(std::move(stream)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ISequentialStream && iid != IID_IStream) return E_NOINTERFACE;
        *out = static_cast<IStream*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Read(void* buffer, ULONG bytes, ULONG* read) override {
        return stream_->Read(buffer, bytes, read);
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG* written) override {
        if (written) *written = 0;
        return STG_E_ACCESSDENIED;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER step, DWORD origin, ULARGE_INTEGER* cursor) override {
        return stream_->Seek(step, origin, cursor);
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream* out, ULARGE_INTEGER bytes, ULARGE_INTEGER* read, ULARGE_INTEGER* written) override {
        return stream_->CopyTo(out, bytes, read, written);
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Revert() override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD flags) override { return stream_->Stat(stat, flags); }
    HRESULT STDMETHODCALLTYPE Clone(IStream** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        ComPtr<IStream> clone;
        auto status = SHCreateStreamOnFileEx(file_->path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &clone);
        if (FAILED(status)) return status;
        ULARGE_INTEGER offset{};
        if (FAILED(status = stream_->Seek({}, STREAM_SEEK_CUR, &offset))) return status;
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(offset.QuadPart);
        if (FAILED(status = clone->Seek(position, STREAM_SEEK_SET, nullptr))) return status;
        *out = new (std::nothrow) ClipboardFileStream(file_, std::move(clone));
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<ULONG> references_{1};
    std::shared_ptr<TemporaryFile> file_;
    ComPtr<IStream> stream_;
};

class ClipboardFileData final : public IDataObject {
public:
    ClipboardFileData(std::shared_ptr<TemporaryFile> file, const FILEDESCRIPTORW& descriptor,
                      CLIPFORMAT group, CLIPFORMAT contents, CLIPFORMAT preferred)
        : file_(std::move(file)), descriptor_(descriptor), formats_{{
            {group, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
            {contents, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM},
            {preferred, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        }} {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDataObject) return E_NOINTERFACE;
        *out = static_cast<IDataObject*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (!format) return E_POINTER;
        if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        const auto found = std::ranges::find(formats_, format->cfFormat, &FORMATETC::cfFormat);
        if (found == formats_.end()) return DV_E_FORMATETC;
        if (!(found->tymed & format->tymed)) return DV_E_TYMED;
        if (format->lindex != found->lindex && !(found->tymed == TYMED_ISTREAM && format->lindex == -1)) return DV_E_LINDEX;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (!medium) return E_POINTER;
        *medium = {};
        auto status = QueryGetData(format);
        if (FAILED(status)) return status;
        if (format->cfFormat == formats_[1].cfFormat) {
            ComPtr<IStream> stream;
            status = SHCreateStreamOnFileEx(file_->path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream);
            if (FAILED(status)) return status;
            medium->pstm = new (std::nothrow) ClipboardFileStream(file_, std::move(stream));
            if (!medium->pstm) return E_OUTOFMEMORY;
            medium->tymed = TYMED_ISTREAM;
            return S_OK;
        }
        const bool group = format->cfFormat == formats_[0].cfFormat;
        const auto storage = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, group ? sizeof(FILEGROUPDESCRIPTORW) : sizeof(DWORD));
        if (!storage) return E_OUTOFMEMORY;
        auto* contents = GlobalLock(storage);
        if (!contents) { GlobalFree(storage); return E_OUTOFMEMORY; }
        if (group) {
            auto& files = *static_cast<FILEGROUPDESCRIPTORW*>(contents);
            files.cItems = 1;
            files.fgd[0] = descriptor_;
        } else {
            *static_cast<DWORD*>(contents) = DROPEFFECT_COPY;
        }
        GlobalUnlock(storage);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = storage;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(formats_.size()), formats_.data(), out);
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
    std::shared_ptr<TemporaryFile> file_;
    FILEDESCRIPTORW descriptor_;
    std::array<FORMATETC, 3> formats_;
};
} // namespace

std::wstring recording_file_name(bool gif) {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t name[40]{};
    swprintf_s(name, L"WSnip-%04u%02u%02u-%02u%02u%02u.%ls", static_cast<unsigned>(time.wYear),
        static_cast<unsigned>(time.wMonth), static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
        static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond), gif ? L"gif" : L"mp4");
    return name;
}

namespace {
HRESULT describe_clipboard_file(const std::filesystem::path& temporary, const wchar_t* display_name,
                                ComPtr<IDataObject>& object, std::shared_ptr<TemporaryFile>& backing) {
    if (temporary.empty() || !display_name || !*display_name) return E_INVALIDARG;
    WIN32_FILE_ATTRIBUTE_DATA source{};
    if (!GetFileAttributesExW(temporary.c_str(), GetFileExInfoStandard, &source)) return HRESULT_FROM_WIN32(GetLastError());
    if (source.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return E_INVALIDARG;
    const auto group = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
    const auto contents = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
    const auto preferred = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    if (!group || !contents || !preferred) return E_FAIL;
    FILEDESCRIPTORW descriptor{};
    if (wcslen(display_name) >= std::size(descriptor.cFileName) || wcspbrk(display_name, L"\\/:*?\"<>|")) return E_INVALIDARG;
    wcscpy_s(descriptor.cFileName, display_name);
    descriptor.dwFlags = static_cast<DWORD>(FD_UNICODE | FD_ATTRIBUTES | FD_FILESIZE | FD_WRITESTIME);
    descriptor.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    descriptor.ftLastWriteTime = source.ftLastWriteTime;
    descriptor.nFileSizeHigh = source.nFileSizeHigh;
    descriptor.nFileSizeLow = source.nFileSizeLow;
    try {
        auto file = std::make_shared<TemporaryFile>();
        ComPtr<IDataObject> next;
        next.Attach(new ClipboardFileData(file, descriptor, group, contents, preferred));
        file->path = temporary;
        backing = std::move(file);
        object = std::move(next);
        return S_OK;
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
}

} // namespace

HRESULT make_clipboard_file(const std::filesystem::path& temporary, const wchar_t* display_name, ComPtr<IDataObject>& object) {
    std::shared_ptr<TemporaryFile> backing;
    const auto status = describe_clipboard_file(temporary, display_name, object, backing);
    if (SUCCEEDED(status)) backing->adopted = true;
    return status;
}

HRESULT put_recording_on_clipboard(const std::filesystem::path& temporary, bool gif, ComPtr<IDataObject>& object) {
    try {
        const auto name = recording_file_name(gif);
        ComPtr<IDataObject> next;
        std::shared_ptr<TemporaryFile> backing;
        auto status = describe_clipboard_file(temporary, name.c_str(), next, backing);
        if (FAILED(status)) return status;
        status = OleSetClipboard(next.Get());
        if (SUCCEEDED(status)) {
            backing->adopted = true;
            object = std::move(next);
        }
        return status;
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
}

HRESULT drag_copy(IDataObject& object) {
    ComPtr<IDropSource> source;
    source.Attach(new (std::nothrow) CopyDragSource);
    if (!source) return E_OUTOFMEMORY;
    DWORD effect{};
    return DoDragDrop(&object, source.Get(), DROPEFFECT_COPY, &effect);
}

} // namespace wsnip::win
