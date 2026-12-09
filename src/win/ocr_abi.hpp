#pragma once

#include <asyncinfo.h>
#include <roapi.h>
#include <windows.graphics.imaging.h>
#include <winstring.h>

namespace wsnip::win::ocr_abi {

// Windows.Media.Ocr is part of the Windows SDK. Declare the small ABI surface here so
// the same engine can also be built by toolchains that omit windows.media.ocr.h.
namespace foundation = ABI::Windows::Foundation;
namespace imaging = ABI::Windows::Graphics::Imaging;

inline constexpr GUID engine_statics_iid{0x5bffa85a, 0x3384, 0x3540, {0x99, 0x40, 0x69, 0x91, 0x20, 0xd4, 0x28, 0xa8}};
inline constexpr GUID completion_iid{0x989c1371, 0x444a, 0x5e7e, {0xb1, 0x97, 0x9e, 0xaa, 0xf9, 0xd2, 0x82, 0x9a}};
inline constexpr GUID memory_access_iid{0x5b0d3235, 0x4dba, 0x4d44, {0x86, 0x5e, 0x8f, 0x1d, 0x0e, 0x4f, 0xd0, 0x4d}};

struct Word : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_BoundingRect(foundation::Rect*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Text(HSTRING*) = 0;
};

template<class T>
struct VectorView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32, T**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32*) = 0;
};

struct Line : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Words(VectorView<Word>**) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Text(HSTRING*) = 0;
};

struct Result : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Lines(VectorView<Line>**) = 0;
};

struct AsyncResult;
struct Completion : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Invoke(AsyncResult*, AsyncStatus) = 0;
};

struct AsyncResult : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(Completion*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(Completion**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(Result**) = 0;
};

struct Engine : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE RecognizeAsync(imaging::ISoftwareBitmap*, AsyncResult**) = 0;
};

struct EngineStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_MaxImageDimension(UINT32*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_AvailableRecognizerLanguages(VectorView<IInspectable>**) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsLanguageSupported(IInspectable*, boolean*) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryCreateFromLanguage(IInspectable*, Engine**) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryCreateFromUserProfileLanguages(Engine**) = 0;
};

struct MemoryAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetBuffer(BYTE**, UINT32*) = 0;
};

} // namespace wsnip::win::ocr_abi
