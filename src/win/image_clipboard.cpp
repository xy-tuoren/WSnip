#include "win/image_clipboard.hpp"

#include <shlobj.h>
#include <atomic>
#include <cstring>
#include <new>

namespace wsnip::win {
namespace {
enum FormatSlot { Png, Dib, FileDescriptor, FileContents, DropEffect, FormatCount };

class ClipboardImageData final : public IDataObject {
public:
    ClipboardImageData(const Image& image, std::array<FORMATETC, FormatCount> formats)
        : image_(image), formats_(formats) {
        const auto name = default_image_path({}, image, ImageFormat::PNG).filename().wstring();
        wcscpy_s(file_.cFileName, name.c_str());
        file_.dwFlags = FD_UNICODE | FD_ATTRIBUTES | FD_WRITESTIME;
        file_.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
        GetSystemTimeAsFileTime(&file_.ftLastWriteTime);
    }

    const Image& image() const { return image_; }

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
        const auto format = std::ranges::find(formats_, request->cfFormat, &FORMATETC::cfFormat);
        if (format == formats_.end()) return DV_E_FORMATETC;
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
        HGLOBAL storage{};
        if (format == formats_[Dib].cfFormat) storage = encode_clipboard_dib(image_);
        else if (format == formats_[FileDescriptor].cfFormat) {
            FILEGROUPDESCRIPTORW group{};
            group.cItems = 1;
            group.fgd[0] = file_;
            storage = copy_storage(&group, sizeof(group));
        } else if (format == formats_[DropEffect].cfFormat) {
            const DWORD effect = DROPEFFECT_COPY;
            storage = copy_storage(&effect, sizeof(effect));
        } else {
            if (!png_) png_ = encode_clipboard_png(image_);
            if (!png_) return E_FAIL;
            storage = duplicate_clipboard_stream(*png_.Get());
            if (storage && format == formats_[FileContents].cfFormat && (request->tymed & TYMED_ISTREAM)) {
                const auto status = CreateStreamOnHGlobal(storage, TRUE, &medium->pstm);
                if (FAILED(status)) { GlobalFree(storage); return status; }
                medium->tymed = TYMED_ISTREAM;
                return S_OK;
            }
        }
        if (!storage) return E_OUTOFMEMORY;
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
    static HGLOBAL copy_storage(const void* source, size_t size) {
        const auto storage = GlobalAlloc(GMEM_MOVEABLE, size);
        if (!storage) return nullptr;
        auto* destination = GlobalLock(storage);
        if (!destination) { GlobalFree(storage); return nullptr; }
        std::memcpy(destination, source, size);
        GlobalUnlock(storage);
        return storage;
    }

    std::atomic<ULONG> references_{1};
    Image image_;
    std::array<FORMATETC, FormatCount> formats_;
    FILEDESCRIPTORW file_{};
    ComPtr<IStream> png_;
};
} // namespace

HRESULT make_image_clipboard_data(const Image& image, ComPtr<IDataObject>& object) {
    if (image.empty()) return E_INVALIDARG;
    const auto png = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"PNG"));
    const auto group = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
    const auto files = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
    const auto effect = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    if (!png || !group || !files || !effect) return E_FAIL;
    const std::array<FORMATETC, FormatCount> formats{{
        {png, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {CF_DIBV5, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {group, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        {files, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL | TYMED_ISTREAM},
        {effect, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
    }};
    try {
        object.Attach(new ClipboardImageData(image, formats));
    } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
    return S_OK;
}

void CaptureClipboard::open(HWND owner) { listening_ = AddClipboardFormatListener(owner) != FALSE; }

bool CaptureClipboard::copy(HWND owner, const Image& image, uint64_t* ticket) {
    ComPtr<IDataObject> offer;
    if (listening_ && SUCCEEDED(make_image_clipboard_data(image, offer)) && SUCCEEDED(OleSetClipboard(offer.Get()))) {
        current_ = std::move(offer);
        eager_sequence_ = 0;
    } else {
        if (!copy_image(owner, image)) return false;
        current_.Reset();
        eager_sequence_ = GetClipboardSequenceNumber();
    }
    ++ticket_;
    if (ticket) *ticket = ticket_;
    return true;
}

Image CaptureClipboard::snapshot(HWND owner, uint64_t ticket) const {
    if (!ticket || ticket_ != ticket) return {};
    if (current_ && OleIsCurrentClipboard(current_.Get()) == S_OK)
        return static_cast<const ClipboardImageData*>(current_.Get())->image();
    if (!eager_sequence_ || GetClipboardSequenceNumber() != eager_sequence_) return {};
    auto image = paste_image(owner);
    if (GetClipboardSequenceNumber() != eager_sequence_) return {};
    return image;
}

void CaptureClipboard::changed() {
    if (current_ && OleIsCurrentClipboard(current_.Get()) == S_FALSE) current_.Reset();
}

void CaptureClipboard::close(HWND owner) {
    if (listening_) RemoveClipboardFormatListener(owner);
    listening_ = false;
    if (current_ && OleIsCurrentClipboard(current_.Get()) == S_OK) OleFlushClipboard();
    current_.Reset();
    eager_sequence_ = 0;
}

} // namespace wsnip::win
