#include "win/graphics_capture.hpp"

#include <cstdio>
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
                ID3D11Device& device, ID3D11DeviceContext& context, ComPtr<ID3D11Texture2D>& staging, const FrameReader& read) {
    ComPtr<dx::Direct3D11::IDirect3DSurface> surface;
    ComPtr<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(frame.get_Surface(&surface)) || !surface || FAILED(surface.As(&access)) ||
        FAILED(access->GetInterface(IID_PPV_ARGS(&texture)))) return false;

    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    const auto width = static_cast<UINT>(crop.width());
    const auto height = static_cast<UINT>(crop.height());
    if (desc.Width < static_cast<UINT>(crop.right) || desc.Height < static_cast<UINT>(crop.bottom) || desc.Format != format ||
        desc.SampleDesc.Count != 1) return false;
    D3D11_TEXTURE2D_DESC previous{};
    if (staging) staging->GetDesc(&previous);
    if (previous.Width != width || previous.Height != height || previous.Format != format) {
        staging.Reset();
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = desc.BindFlags = 0;
        if (FAILED(device.CreateTexture2D(&desc, nullptr, &staging))) return false;
    }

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

DWORD time_until(ULONGLONG deadline) {
    const auto now = GetTickCount64();
    return now < deadline ? static_cast<DWORD>(deadline - now) : 0;
}

} // namespace

struct GraphicsCapture::Session {
    struct Apartment {
        HRESULT status = RoInitialize(RO_INIT_MULTITHREADED);
        ~Apartment() { if (SUCCEEDED(status)) RoUninitialize(); }
    } apartment;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<capture::IGraphicsCaptureItem> item;
    CaptureResource<capture::IDirect3D11CaptureFramePool> pool;
    CaptureResource<capture::IGraphicsCaptureSession> capture_session;
    ComPtr<FrameArrived> frame_handler;
    HANDLE frame_event{};
    EventRegistrationToken token{};
    gfx::SizeInt32 size{};
    Rect crop;
    DXGI_FORMAT format{};
    bool subscribed{};

    ~Session() {
        if (subscribed) pool.value->remove_FrameArrived(token);
    }

    bool open(HWND window, HMONITOR monitor, Rect region, Point expected, dx::DirectXPixelFormat pixel_format) {
        if (FAILED(apartment.status)) return false;
        const auto interop = activation_factory<IGraphicsCaptureItemInterop>(L"Windows.Graphics.Capture.GraphicsCaptureItem");
        if (!interop) return false;
        const auto created = window ? interop->CreateForWindow(window, IID_PPV_ARGS(&item))
                                    : interop->CreateForMonitor(monitor, IID_PPV_ARGS(&item));
        if (FAILED(created) || !item || FAILED(item->get_Size(&size))) {
            std::fprintf(stderr, "WGC create capture item HRESULT=%08lx\n", static_cast<unsigned long>(created));
            return false;
        }
        const Rect bounds{0, 0, size.Width, size.Height};
        if (!capture_pixel_count(bounds)) return false;
        if (monitor && (bounds != Rect{0, 0, expected.x, expected.y} || region.empty() || intersect(bounds, region) != region))
            return false;
        crop = region;
        format = static_cast<DXGI_FORMAT>(pixel_format);

        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IInspectable> inspectable;
        ComPtr<dx::Direct3D11::IDirect3DDevice> direct;
        const auto d3d_status = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                                 nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
        if (FAILED(d3d_status)) std::fprintf(stderr, "WGC D3D11 device HRESULT=%08lx\n", static_cast<unsigned long>(d3d_status));
        if (FAILED(d3d_status) || FAILED(device.As(&dxgi)) ||
            FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &inspectable)) || FAILED(inspectable.As(&direct))) return false;

        const auto factory = activation_factory<capture::IDirect3D11CaptureFramePoolStatics2>(
            L"Windows.Graphics.Capture.Direct3D11CaptureFramePool");
        if (!factory || FAILED(factory->CreateFreeThreaded(direct.Get(), pixel_format, 1, size, &pool.value)) ||
            !pool.value || FAILED(pool.value->CreateCaptureSession(item.Get(), &capture_session.value)) ||
            !capture_session.value) return false;
        ComPtr<capture::IGraphicsCaptureSession2> settings;
        if (FAILED(capture_session.value.As(&settings)) || FAILED(settings->put_IsCursorCaptureEnabled(false))) return false;

        auto* signal = new FrameSignal;
        frame_handler.Attach(signal);
        frame_event = signal->event;
        if (!frame_event || FAILED(pool.value->add_FrameArrived(frame_handler.Get(), &token))) return false;
        subscribed = true;
        const auto started = capture_session.value->StartCapture();
        std::fprintf(stderr, "WGC start HRESULT=%08lx format=%d item=%dx%d\n", static_cast<unsigned long>(started),
                     static_cast<int>(format), size.Width, size.Height);
        return SUCCEEDED(started);
    }

    State read(const FrameReader& reader, DWORD wait_ms) {
        const auto deadline = GetTickCount64() + wait_ms;
        // All frame and surface references leave scope before the pool closes.
        CaptureResource<capture::IDirect3D11CaptureFrame> frame;
        for (;;) {
            if (FAILED(pool.value->TryGetNextFrame(&frame.value))) return State::Failed;
            if (frame.value) break;
            const auto remaining = time_until(deadline);
            if (!remaining) return State::Pending;
            switch (WaitForSingleObject(frame_event, remaining)) {
            case WAIT_OBJECT_0: break;
            case WAIT_TIMEOUT: std::fputs("WGC has not produced a frame\n", stderr); return State::Pending;
            default: return State::Failed;
            }
        }
        gfx::SizeInt32 content{};
        // A window's frame pool can include the invisible resize border.
        if (FAILED(frame.value->get_ContentSize(&content))) return State::Failed;
        const Rect bounds{0, 0, content.Width, content.Height};
        if (!capture_pixel_count(bounds) || content.Width > size.Width || content.Height > size.Height ||
            (!crop.empty() && bounds != Rect{0, 0, size.Width, size.Height})) return State::Failed;
        const auto area = crop.empty() ? bounds : crop;
        return read_frame(*frame.value.Get(), area, format, *device.Get(), *context.Get(), staging, reader)
            ? State::Frame : State::Failed;
    }
};

GraphicsCapture::GraphicsCapture() = default;
GraphicsCapture::~GraphicsCapture() = default;

bool GraphicsCapture::open_window(HWND window, bool hdr) {
    auto session = std::make_unique<Session>();
    const auto format = hdr ? dx::DirectXPixelFormat_R16G16B16A16Float : dx::DirectXPixelFormat_B8G8R8A8UIntNormalized;
    if (!window || !session->open(window, nullptr, {}, {}, format)) return false;
    session_ = std::move(session);
    return true;
}

bool GraphicsCapture::open_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size) {
    auto session = std::make_unique<Session>();
    if (!monitor || !session->open(nullptr, monitor, crop, display_size, dx::DirectXPixelFormat_R16G16B16A16Float)) return false;
    session_ = std::move(session);
    return true;
}

GraphicsCapture::State GraphicsCapture::read(const FrameReader& reader, DWORD wait_ms) {
    return session_ ? session_->read(reader, wait_ms) : State::Failed;
}

size_t capture_pixel_count(Rect bounds) {
    const auto width = static_cast<int64_t>(bounds.right) - bounds.left;
    const auto height = static_cast<int64_t>(bounds.bottom) - bounds.top;
    constexpr int limit = D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width <= 0 || height <= 0 || width > limit || height > limit) return 0;
    const auto area = static_cast<uint64_t>(width * height);
    return area <= Image::max_pixels ? static_cast<size_t>(area) : 0;
}

bool read_graphics_window(HWND window, bool hdr, ULONGLONG deadline, const FrameReader& read) {
    if (!time_until(deadline)) return false;
    GraphicsCapture capture;
    return capture.open_window(window, hdr) &&
        capture.read(read, std::min<DWORD>(450, time_until(deadline))) == GraphicsCapture::State::Frame;
}

bool read_graphics_hdr_monitor(HMONITOR monitor, Rect crop, Point display_size, ULONGLONG deadline,
                               const FrameReader& read) {
    if (!time_until(deadline)) return false;
    GraphicsCapture capture;
    return capture.open_hdr_monitor(monitor, crop, display_size) &&
        capture.read(read, time_until(deadline)) == GraphicsCapture::State::Frame;
}

} // namespace wsnip::win
