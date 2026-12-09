#include "win/window_capture_frame.hpp"
#include "win/graphics.hpp"

#include <atomic>
#include <cstring>
#include <d3d11.h>
#include <dwmapi.h>
#include <roapi.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winstring.h>

namespace wsnip::win::window_capture_detail {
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

bool is_current(WindowCaptureTarget target) {
    DWORD process{};
    if (!target.thread || GetWindowThreadProcessId(target.window, &process) != target.thread ||
        process != target.process || !IsWindowVisible(target.window) || IsIconic(target.window)) return false;
    DWORD cloaked{};
    return FAILED(DwmGetWindowAttribute(target.window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

struct DpiContext {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiContext() { if (previous) SetThreadDpiAwarenessContext(previous); }
};

bool read_frame(capture::IDirect3D11CaptureFrame& frame, gfx::SizeInt32 size,
                ID3D11Device& device, ID3D11DeviceContext& context, std::span<std::byte> pixels) {
    ComPtr<dx::Direct3D11::IDirect3DSurface> surface;
    ComPtr<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
    ComPtr<ID3D11Texture2D> texture, staging;
    if (FAILED(frame.get_Surface(&surface)) || !surface || FAILED(surface.As(&access)) ||
        FAILED(access->GetInterface(IID_PPV_ARGS(&texture)))) return false;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const auto width = static_cast<UINT>(size.Width);
    const auto height = static_cast<UINT>(size.Height);
    if (desc.Width < width || desc.Height < height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        desc.SampleDesc.Count != 1) return false;
    desc.Width = width;
    desc.Height = height;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = desc.BindFlags = 0;
    if (FAILED(device.CreateTexture2D(&desc, nullptr, &staging))) return false;

    const D3D11_BOX region{0, 0, 0, width, height, 1};
    context.CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &region);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context.Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    struct Unmap {
        ID3D11DeviceContext& context;
        ID3D11Texture2D& texture;
        ~Unmap() { context.Unmap(&texture, 0); }
    } unmap{context, *staging.Get()};

    const auto row_bytes = static_cast<size_t>(width) * sizeof(uint32_t);
    if (!mapped.pData || mapped.RowPitch < row_bytes || pixels.size() < row_bytes * height) return false;
    const auto* source = static_cast<const std::byte*>(mapped.pData);
    for (size_t y = 0; y < height; ++y)
        std::memcpy(pixels.data() + y * row_bytes, source + y * mapped.RowPitch, row_bytes);
    return true;
}

Rect frame_bounds(HWND window, gfx::SizeInt32 size) {
    RECT window_rect{}, visible{};
    if (!GetWindowRect(window, &window_rect)) return {};
    const auto matches = [size](Rect r) { return r.width() == size.Width && r.height() == size.Height; };
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible))) &&
        matches(rect(visible))) return rect(visible);
    return matches(rect(window_rect)) ? rect(window_rect) : Rect{};
}

} // namespace

size_t pixel_count(Rect bounds) {
    const auto width = static_cast<int64_t>(bounds.right) - bounds.left;
    const auto height = static_cast<int64_t>(bounds.bottom) - bounds.top;
    constexpr int limit = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width <= 0 || height <= 0 || width > limit || height > limit) return 0;
    const auto area = static_cast<uint64_t>(width * height);
    return area <= Image::max_pixels ? static_cast<size_t>(area) : 0;
}

size_t frame_capacity(WindowCaptureTarget target) {
    const DpiContext dpi_context;
    RECT outer{}, visible{};
    if (!is_current(target) || !GetWindowRect(target.window, &outer)) return 0;
    DwmGetWindowAttribute(target.window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible));
    return std::max(pixel_count(rect(outer)), pixel_count(rect(visible)));
}

std::optional<Rect> read_window_frame(WindowCaptureTarget target, std::span<std::byte> pixels) {
    if (!is_current(target) || FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return {};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    const DpiContext dpi_context;

    const auto interop = activation_factory<IGraphicsCaptureItemInterop>(L"Windows.Graphics.Capture.GraphicsCaptureItem");
    ComPtr<capture::IGraphicsCaptureItem> item;
    gfx::SizeInt32 size{};
    if (!interop || FAILED(interop->CreateForWindow(target.window, IID_PPV_ARGS(&item))) || !item ||
        FAILED(item->get_Size(&size)) || !pixel_count({0, 0, size.Width, size.Height})) return {};

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IInspectable> inspectable;
    ComPtr<dx::Direct3D11::IDirect3DDevice> direct;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context)) || FAILED(device.As(&dxgi)) ||
        FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &inspectable)) || FAILED(inspectable.As(&direct))) return {};

    const auto factory = activation_factory<capture::IDirect3D11CaptureFramePoolStatics2>(
        L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
    CaptureResource<capture::IDirect3D11CaptureFramePool> pool;
    CaptureResource<capture::IGraphicsCaptureSession> session;
    if (!factory || FAILED(factory->CreateFreeThreaded(direct.Get(),
            dx::DirectXPixelFormat_B8G8R8A8UIntNormalized, 1, size, &pool.value)) ||
        !pool.value || FAILED(pool.value->CreateCaptureSession(item.Get(), &session.value)) || !session.value) return {};
    ComPtr<capture::IGraphicsCaptureSession2> settings;
    if (FAILED(session.value.As(&settings)) || FAILED(settings->put_IsCursorCaptureEnabled(false))) return {};

    auto* signal = new FrameSignal;
    ComPtr<FrameArrived> handler;
    handler.Attach(signal);
    const auto event = signal->event;
    EventRegistrationToken token{};
    if (!event || FAILED(pool.value->add_FrameArrived(handler.Get(), &token))) return {};
    struct Subscription {
        capture::IDirect3D11CaptureFramePool& pool;
        EventRegistrationToken token;
        ~Subscription() { pool.remove_FrameArrived(token); }
    } subscription{*pool.value.Get(), token};
    if (FAILED(session.value->StartCapture())) return {};

    const auto deadline = GetTickCount64() + 450;
    // The frame and all surface references must be released before the pool.
    CaptureResource<capture::IDirect3D11CaptureFrame> frame;
    while (!frame.value) {
        const auto now = GetTickCount64();
        if (now >= deadline || WaitForSingleObject(event, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) return {};
        if (FAILED(pool.value->TryGetNextFrame(&frame.value))) return {};
    }
    gfx::SizeInt32 content{};
    // The pool can include the invisible resize border. ContentSize carries
    // the actual pixels, and may be smaller even if the window never resized.
    if (FAILED(frame.value->get_ContentSize(&content)) || !pixel_count({0, 0, content.Width, content.Height}) ||
        content.Width > size.Width || content.Height > size.Height || !is_current(target)) return {};
    const auto bounds = frame_bounds(target.window, content);
    if (bounds.empty() || !read_frame(*frame.value.Get(), content, *device.Get(), *context.Get(), pixels)) return {};
    return bounds;
}

} // namespace wsnip::win::window_capture_detail
