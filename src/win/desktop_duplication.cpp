#include "win/desktop_duplication.hpp"
#include "core/recording.hpp"

#include <cstddef>
#include <cstring>
#include <utility>

namespace wsnip::win {
namespace {
struct MonitorOutput {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
    Rect desktop;
};

MonitorOutput find_output(Rect region) {
    const auto center = handle_point(region, Handle::None);
    const auto monitor = MonitorFromPoint({center.x, center.y}, MONITOR_DEFAULTTONULL);
    if (!monitor) return {};
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return {};
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, &adapter))) break;
        for (UINT j = 0;; ++j) {
            ComPtr<IDXGIOutput> output;
            if (FAILED(adapter->EnumOutputs(j, &output))) break;
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor || !desc.AttachedToDesktop) continue;
            // Desktop Duplication exposes rotated outputs as unrotated textures.
            // Use the GDI source for those until their crop mapping is supported.
            const auto desktop = rect(desc.DesktopCoordinates);
            if (desc.Rotation != DXGI_MODE_ROTATION_IDENTITY || intersect(region, desktop) != region) return {};
            ComPtr<IDXGIOutput1> capture;
            if (FAILED(output.As(&capture))) return {};
            return {std::move(adapter), std::move(capture), desktop};
        }
    }
    return {};
}

bool visible_cursor_near(Rect region) {
    CURSORINFO pointer{};
    pointer.cbSize = sizeof(pointer);
    if (!GetCursorInfo(&pointer) || pointer.flags != CURSOR_SHOWING) return false;
    const int dpi = monitor_dpi(point(pointer.ptScreenPos));
    const int reach = std::max(GetSystemMetricsForDpi(SM_CXCURSOR, dpi), GetSystemMetricsForDpi(SM_CYCURSOR, dpi));
    return region.inflated(reach).contains(point(pointer.ptScreenPos));
}
} // namespace

std::optional<Image> FrameReadback::read_pixels(std::span<const uint32_t> pixels, Point source, size_t stride) const {
    if (size != Point{}) return recording_from_bgrx({pixels, source, stride}, size, previous);
    if (previous && previous->matches_bgrx(source.x, source.y, pixels, stride, transposed)) return std::nullopt;
    return Image::from_bgrx(source.x, source.y, pixels, stride);
}

std::optional<Image> FrameReadback::read_texture(const D3D11_MAPPED_SUBRESOURCE& mapped, Point source) const {
    // RowPitch can include padding. Do not read past the last visible pixel
    // or retain any mapped pointer beyond the read lease.
    if (!mapped.pData || source.x <= 0 || source.y <= 0 || mapped.RowPitch % sizeof(uint32_t) ||
        static_cast<uint64_t>(source.x) * source.y > Image::max_pixels) return Image{};
    const size_t stride = mapped.RowPitch / sizeof(uint32_t);
    if (stride < static_cast<size_t>(source.x)) return Image{};
    const size_t count = (source.y - 1) * stride + source.x;
    const std::span<const uint32_t> pixels{static_cast<const uint32_t*>(mapped.pData), count};
    return read_pixels(pixels, source, stride);
}

bool DesktopDuplication::open(Rect region, bool without_cursor) {
    if (region.empty() || static_cast<uint64_t>(region.width()) * region.height() > Image::max_pixels) return false;
    const auto source = find_output(region);
    if (!source.output) return false;
    ComPtr<ID3D11Device> device;
    if (FAILED(D3D11CreateDevice(source.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, &context_))) return false;
    if (FAILED(source.output->DuplicateOutput(device.Get(), &duplication_))) { close(); return false; }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(region.width());
    desc.Height = static_cast<UINT>(region.height());
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging_))) { close(); return false; }
    crop_ = region.offset(-source.desktop.left, -source.desktop.top);
    if (without_cursor) cursor_free_region_ = region;
    return true;
}

bool DesktopDuplication::intersects_update(UINT bytes) {
    if (!bytes || bytes > 512 * 1024) return true;
    dirty_.resize((bytes + sizeof(RECT) - 1) / sizeof(RECT));
    UINT used{};
    if (FAILED(duplication_->GetFrameDirtyRects(static_cast<UINT>(dirty_.size() * sizeof(RECT)), dirty_.data(), &used))) return true;
    for (size_t i = 0; i < used / sizeof(RECT); ++i)
        if (!intersect(rect(dirty_[i]), crop_).empty()) return true;
    moved_.resize((bytes + sizeof(DXGI_OUTDUPL_MOVE_RECT) - 1) / sizeof(DXGI_OUTDUPL_MOVE_RECT));
    if (FAILED(duplication_->GetFrameMoveRects(static_cast<UINT>(moved_.size() * sizeof(moved_.front())), moved_.data(), &used))) return true;
    for (size_t i = 0; i < used / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i)
        if (!intersect(rect(moved_[i].DestinationRect), crop_).empty()) return true;
    return false;
}

void DesktopDuplication::update_pointer(DuplicationPointer& pointer, const DXGI_OUTDUPL_FRAME_INFO& info) {
    if (info.LastMouseUpdateTime.QuadPart) {
        const bool visible = info.PointerPosition.Visible != FALSE;
        const auto position = point(info.PointerPosition.Position);
        const Point origin{position.x - crop_.left, position.y - crop_.top};
        if (visible != pointer.visible || (visible && origin != pointer.origin)) ++pointer.revision;
        pointer.visible = visible;
        pointer.origin = origin;
    }
    if (!info.PointerShapeBufferSize) return;
    ++pointer.revision;
    auto& shape = pointer.shape;
    constexpr UINT shape_limit = 4 * 1024 * 1024;
    if (info.PointerShapeBufferSize > shape_limit) { shape.bytes.clear(); return; }
    shape.bytes.resize(info.PointerShapeBufferSize);
    DXGI_OUTDUPL_POINTER_SHAPE_INFO details{};
    UINT size{};
    if (FAILED(duplication_->GetFramePointerShape(info.PointerShapeBufferSize, shape.bytes.data(), &size, &details)) ||
        size > shape.bytes.size() || details.Width > 1024 || details.Height > 2048) {
        shape.bytes.clear();
        return;
    }
    const bool monochrome = details.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    shape.format = monochrome ? CursorFormat::Monochrome :
        details.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR ? CursorFormat::MaskedColor : CursorFormat::Color;
    shape.size = {static_cast<int>(details.Width), static_cast<int>(monochrome ? details.Height / 2 : details.Height)};
    shape.pitch = details.Pitch;
    shape.bytes.resize(size);
}

DesktopDuplication::State DesktopDuplication::read(Image& image, bool force, DuplicationPointer* pointer,
                                                  FrameReadback request) {
    if (!duplication_) return State::Unavailable;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    const auto acquired = duplication_->AcquireNextFrame(has_image_ ? 0 : 85, &info, &resource);
    if (acquired == DXGI_ERROR_WAIT_TIMEOUT) return has_image_ ? State::Unchanged : State::Unavailable;
    if (FAILED(acquired)) return State::Unavailable;
    struct FrameLease {
        IDXGIOutputDuplication& source;
        ~FrameLease() { source.ReleaseFrame(); }
    } lease{*duplication_.Get()};
    if (pointer) update_pointer(*pointer, info);
    if (info.LastMouseUpdateTime.QuadPart) separate_cursor_ = info.PointerPosition.Visible != FALSE;
    // A pointer-only update can arrive before the driver has a desktop image.
    // Fall back to a screen read instead of seeding the session with a black frame.
    if (!has_image_ && !info.LastPresentTime.QuadPart) return State::Unavailable;
    if (has_image_ && !force && (!info.LastPresentTime.QuadPart || !intersects_update(info.TotalMetadataBufferSize)))
        return State::Unchanged;
    // Some display drivers compose the pointer into the desktop texture. Switch to GDI before using that frame.
    if (!cursor_free_region_.empty() && !separate_cursor_ && visible_cursor_near(cursor_free_region_))
        return State::Unavailable;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) return State::Unavailable;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (crop_.left < 0 || crop_.top < 0 || static_cast<UINT>(crop_.right) > desc.Width ||
        static_cast<UINT>(crop_.bottom) > desc.Height || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) return State::Unavailable;
    const D3D11_BOX box{static_cast<UINT>(crop_.left), static_cast<UINT>(crop_.top), 0,
                        static_cast<UINT>(crop_.right), static_cast<UINT>(crop_.bottom), 1};
    context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return State::Unavailable;
    struct ReadLease {
        ID3D11DeviceContext& context;
        ID3D11Texture2D& texture;
        ~ReadLease() { context.Unmap(&texture, 0); }
    } readback{*context_.Get(), *staging_.Get()};
    const size_t row_size = static_cast<size_t>(crop_.width()) * sizeof(uint32_t);
    if (!mapped.pData || mapped.RowPitch < row_size) return State::Unavailable;
    if (mapped.RowPitch % sizeof(uint32_t) == 0) {
        if (!has_image_ || force) request.previous = nullptr;
        auto next = request.read_texture(mapped, {crop_.width(), crop_.height()});
        if (!next) return State::Unchanged;
        if (next->empty()) return State::Unavailable;
        image = std::move(*next);
        has_image_ = true;
        return State::Changed;
    }
    image = Image(crop_.width(), crop_.height());
    const auto* data = static_cast<const std::byte*>(mapped.pData);
    for (int y = 0; y < image.height(); ++y)
        std::memcpy(image.row(y), data + static_cast<size_t>(y) * mapped.RowPitch, row_size);
    image.make_opaque();
    has_image_ = true;
    return State::Changed;
}

void DesktopDuplication::close() {
    staging_.Reset();
    duplication_.Reset();
    context_.Reset();
    cursor_free_region_ = {};
    has_image_ = false;
    separate_cursor_ = false;
}

RegionCaptureSource::RegionCaptureSource(Rect region, Mode mode)
    : region_(region), use_duplication_(mode != Mode::Gdi && duplication_.open(region, mode == Mode::WithoutCursor)) {}

DesktopDuplication::State RegionCaptureSource::sample(Image& frame, bool force, DuplicationPointer* pointer,
                                                      FrameReadback request) {
    using State = DesktopDuplication::State;
    if (use_duplication_) {
        // A frame from a different backend must refresh cursor handling.
        auto target = request;
        if (last_from_gdi_) target.previous = nullptr;
        const auto result = duplication_.read(frame, force, pointer, target);
        if (result == State::Changed) {
            last_from_gdi_ = false;
            return result;
        }
        if (result == State::Unchanged && !force) return result;
        if (result == State::Unavailable) {
            duplication_.close();
            use_duplication_ = false;
        }
    }
    if (!gdi_) gdi_.emplace(region_);
    if (!gdi_->sample()) return State::Unavailable;
    // Resuming and switching backends must refresh the cached source,
    // even if a pointer or overlay is the only visible change.
    if (force || !last_from_gdi_) request.previous = nullptr;
    auto next = request.read_pixels(gdi_->bgrx(), {region_.width(), region_.height()});
    if (!next) return State::Unchanged;
    if (next->empty()) return State::Unavailable;
    frame = std::move(*next);
    last_from_gdi_ = true;
    if (use_duplication_) gdi_.reset();
    return State::Changed;
}

} // namespace wsnip::win
