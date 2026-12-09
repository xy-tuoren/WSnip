#include "win/graphics_capture.hpp"

#include <atomic>
#include <d3d11.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winstring.h>

namespace wsnip::win {
namespace {

namespace gfx = ABI::Windows::Graphics;
namespace capture = gfx::Capture;
namespace dx = gfx::DirectX;
namespace foundation = ABI::Windows::Foundation;
using FrameArrived = foundation::ITypedEventHandler<capture::Direct3D11CaptureFramePool*, IInspectable*>;

template<class T, size_t N>
ComPtr<T> activation_factory(const wchar_t (&name)[N]) {
    HSTRING_HEADER storage{};
    HSTRING string{};
    ComPtr<T> result;
    if (SUCCEEDED(WindowsCreateStringReference(name, static_cast<UINT32>(N - 1), &storage, &string)))
        RoGetActivationFactory(string, IID_PPV_ARGS(&result));
    return result;
}

template<class T>
struct CaptureResource {
    ComPtr<T> value;
    ~CaptureResource() {
        ComPtr<foundation::IClosable> closable;
        if (value && SUCCEEDED(value.As(&closable))) closable->Close();
    }
};

// The pool signals this callback on its own thread. The delegate owns the
// handle until the last in-flight callback has released its reference.
class FrameSignal final : public FrameArrived, public IAgileObject {
public:
    HANDLE event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == __uuidof(IUnknown) || iid == __uuidof(FrameArrived)) *object = static_cast<FrameArrived*>(this);
        else if (iid == __uuidof(IAgileObject)) *object = static_cast<IAgileObject*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Invoke(capture::IDirect3D11CaptureFramePool*, IInspectable*) override {
        SetEvent(event);
        return S_OK;
    }

private:
    ~FrameSignal() { if (event) CloseHandle(event); }
    std::atomic<ULONG> references_{1};
};

bool read_frame(capture::IDirect3D11CaptureFrame& frame, Rect crop, DXGI_FORMAT format,
                ID3D11Device& device, ID3D11DeviceContext& context, const FrameReader& read) {
    ComPtr<dx::Direct3D11::IDirect3DSurface> surface;
    ComPtr<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(frame.get_Surface(&surface)) || !surface || FAILED(surface.As(&access)) ||
        FAILED(access->GetInterface(IID_PPV_ARGS(&texture)))) return false;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const auto width = static_cast<UINT>(crop.width());
    const auto height = static_cast<UINT>(crop.height());
    if (desc.Width < static_cast<UINT>(crop.right) || desc.Height < static_cast<UINT>(crop.bottom) || desc.Format != format ||
        desc.SampleDesc.Count != 1) return false;
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = desc.BindFlags = 0;
    if (FAILED(device.CreateTexture2D(&desc, nullptr, &staging))) return false;

    const D3D11_BOX region{static_cast<UINT>(crop.left), static_cast<UINT>(crop.top), 0,
                          static_cast<UINT>(crop.right), static_cast<UINT>(crop.bottom), 1};
    context.CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &region);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context.Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    struct Unmap {
        ID3D11DeviceContext& context;
        ID3D11Texture2D& texture;
        ~Unmap() { context.Unmap(&texture, 0); }
    } unmap{context, *staging.Get()};

    const size_t pixel_bytes = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
    const auto row_bytes = static_cast<size_t>(width) * pixel_bytes;
    if (!mapped.pData || mapped.RowPitch < row_bytes) return false;
    const auto size = static_cast<size_t>(height - 1) * mapped.RowPitch + row_bytes;
    return read({{crop.width(), crop.height()}, {static_cast<const std::byte*>(mapped.pData), size}, mapped.RowPitch});
}

bool read_capture_item(HWND window, HMONITOR monitor, Rect crop, Point expected_size, ULONGLONG deadline,
                       const FrameReader& read) {
    auto initialized = RoInitialize(RO_INIT_MULTITHREADED);
    // The app's main thread already owns an OLE STA. The free-threaded pool
    // can signal its agile delegate there without pumping window messages.
    if (initialized == RPC_E_CHANGED_MODE) initialized = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(initialized)) return false;
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;

    const auto interop = activation_factory<IGraphicsCaptureItemInterop>(L"Windows.Graphics.Capture.GraphicsCaptureItem");
    if (!interop) return false;
    ComPtr<capture::IGraphicsCaptureItem> item;
    const auto created = window ? interop->CreateForWindow(window, IID_PPV_ARGS(&item))
                                : interop->CreateForMonitor(monitor, IID_PPV_ARGS(&item));
    gfx::SizeInt32 size{};
    if (FAILED(created) || !item || FAILED(item->get_Size(&size)) ||
        !capture_pixel_count({0, 0, size.Width, size.Height})) return false;
    if (monitor && (size.Width != expected_size.x || size.Height != expected_size.y)) return false;
    const auto pixel_format = monitor ? dx::DirectXPixelFormat_R16G16B16A16Float
                                      : dx::DirectXPixelFormat_B8G8R8A8UIntNormalized;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IInspectable> inspectable;
    ComPtr<dx::Direct3D11::IDirect3DDevice> direct;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)) || FAILED(device.As(&dxgi)) ||
        FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &inspectable)) || FAILED(inspectable.As(&direct))) return false;

    const auto factory = activation_factory<capture::IDirect3D11CaptureFramePoolStatics2>(
        L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
    CaptureResource<capture::IDirect3D11CaptureFramePool> pool;
    CaptureResource<capture::IGraphicsCaptureSession> session;
    if (!factory || FAILED(factory->CreateFreeThreaded(direct.Get(),
            pixel_format, 1, size, &pool.value)) ||
        !pool.value || FAILED(pool.value->CreateCaptureSession(item.Get(), &session.value)) || !session.value) return false;
    ComPtr<capture::IGraphicsCaptureSession2> settings;
    if (FAILED(session.value.As(&settings)) || FAILED(settings->put_IsCursorCaptureEnabled(false))) return false;

    auto* signal = new FrameSignal;
    ComPtr<FrameArrived> handler;
    handler.Attach(signal);
    const auto event = signal->event;
    EventRegistrationToken token{};
    if (!event || FAILED(pool.value->add_FrameArrived(handler.Get(), &token))) return false;
    struct Subscription {
        capture::IDirect3D11CaptureFramePool& pool;
        EventRegistrationToken token;
        ~Subscription() { pool.remove_FrameArrived(token); }
    } subscription{*pool.value.Get(), token};
    if (FAILED(session.value->StartCapture())) return false;

    if (!deadline) deadline = GetTickCount64() + 450;
    // The frame and all surface references must be released before the pool.
    CaptureResource<capture::IDirect3D11CaptureFrame> frame;
    while (!frame.value) {
        const auto now = GetTickCount64();
        if (now >= deadline || WaitForSingleObject(event, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) return false;
        if (FAILED(pool.value->TryGetNextFrame(&frame.value))) return false;
    }
    gfx::SizeInt32 content{};
    // A window's pool can include the invisible resize border. ContentSize
    // carries the actual pixels and may be smaller even without a resize.
    if (FAILED(frame.value->get_ContentSize(&content)) || !capture_pixel_count({0, 0, content.Width, content.Height}) ||
        content.Width > size.Width || content.Height > size.Height) return false;
    const Rect bounds{0, 0, content.Width, content.Height};
    if (monitor) {
        if (bounds.width() != expected_size.x || bounds.height() != expected_size.y ||
            crop.empty() || intersect(bounds, crop) != crop) return false;
    } else {
        crop = bounds;
    }
    return read_frame(*frame.value.Get(), crop, static_cast<DXGI_FORMAT>(pixel_format),
                      *device.Get(), *context.Get(), read);
}

} // namespace

size_t capture_pixel_count(Rect bounds) {
    const auto width = static_cast<int64_t>(bounds.right) - bounds.left;
    const auto height = static_cast<int64_t>(bounds.bottom) - bounds.top;
    constexpr int limit = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width <= 0 || height <= 0 || width > limit || height > limit) return 0;
    const auto area = static_cast<uint64_t>(width * height);
    return area <= Image::max_pixels ? static_cast<size_t>(area) : 0;
}

bool read_graphics_window(HWND window, const FrameReader& read) {
    return window && read_capture_item(window, nullptr, {}, {}, 0, read);
}

bool read_graphics_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size, ULONGLONG deadline,
                               const FrameReader& read) {
    return monitor && GetTickCount64() < deadline && read_capture_item(nullptr, monitor, crop, display_size, deadline, read);
}

} // namespace wsnip::win
