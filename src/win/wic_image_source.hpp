#pragma once

#include "win/graphics.hpp"

#include <atomic>
#include <cstring>
#include <new>

namespace wsnip::win {

// The encoder and its filters are local to a single synchronous export.
// The source image stays alive until all three have been released.
class WicImageSource final : public IWICBitmapSource {
public:
    static ComPtr<IWICBitmapSource> borrow(const Image& image) noexcept {
        ComPtr<IWICBitmapSource> result;
        if (!image.empty()) result.Attach(new (std::nothrow) WicImageSource(image));
        return result;
    }
    static ComPtr<IWICBitmapSource> borrow(const Image&&) = delete;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IWICBitmapSource) return E_NOINTERFACE;
        *out = static_cast<IWICBitmapSource*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --refs_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE GetSize(UINT* width, UINT* height) override {
        if (!width || !height) return E_POINTER;
        *width = static_cast<UINT>(image_.width());
        *height = static_cast<UINT>(image_.height());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelFormat(WICPixelFormatGUID* format) override {
        if (!format) return E_POINTER;
        *format = GUID_WICPixelFormat32bppPBGRA;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetResolution(double* x, double* y) override {
        if (!x || !y) return E_POINTER;
        // Match CreateBitmapFromMemory. The encoder sets DPI only when scaling.
        *x = *y = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CopyPalette(IWICPalette*) override { return WINCODEC_ERR_PALETTEUNAVAILABLE; }
    HRESULT STDMETHODCALLTYPE CopyPixels(const WICRect* area, UINT stride, UINT capacity, BYTE* out) override {
        if (!out) return E_POINTER;
        const auto r = area ? *area : WICRect{0, 0, image_.width(), image_.height()};
        if (r.X < 0 || r.Y < 0 || r.Width <= 0 || r.Height <= 0 ||
            r.X > image_.width() - r.Width || r.Y > image_.height() - r.Height) return E_INVALIDARG;
        const auto bytes = static_cast<size_t>(r.Width) * sizeof(uint32_t);
        if (stride < bytes || static_cast<uint64_t>(r.Height - 1) * stride + bytes > capacity)
            return WINCODEC_ERR_INSUFFICIENTBUFFER;
        for (int y = 0; y < r.Height; ++y)
            std::memcpy(out + static_cast<size_t>(y) * stride, image_.row(r.Y + y) + r.X, bytes);
        return S_OK;
    }

private:
    explicit WicImageSource(const Image& image) : image_(image) {}
    std::atomic<ULONG> refs_{1};
    const Image& image_;
};

} // namespace wsnip::win
