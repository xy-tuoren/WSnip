#include "win/collage_sources.hpp"

namespace wsnip::win {
namespace {
constexpr int proxy_limit = 512;

ComPtr<IWICBitmapFrameDecode> open_frame(IWICImagingFactory& wic, const std::filesystem::path& file, Point& size) {
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width{}, height{};
    if (file.empty() || FAILED(wic.CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                      WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) ||
        !width || !height || static_cast<uint64_t>(width) * height > Image::max_pixels) return {};
    size = {static_cast<int>(width), static_cast<int>(height)};
    return frame;
}

Image sampled_frame(IWICImagingFactory& wic, IWICBitmapSource& frame, Point original, Rect crop, Point size) {
    const Rect bounds{0, 0, original.x, original.y};
    if (crop.empty() || intersect(crop, bounds) != crop || size.x <= 0 || size.y <= 0 ||
        static_cast<uint64_t>(size.x) * size.y > max_collage_pixels) return {};
    // Resample in premultiplied space, including fully transparent source edges.
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic.CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(&frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
    IWICBitmapSource* pixels = converter.Get();
    ComPtr<IWICBitmapClipper> clipper;
    if (crop != bounds) {
        const WICRect region{crop.left, crop.top, crop.width(), crop.height()};
        if (FAILED(wic.CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(pixels, &region))) return {};
        pixels = clipper.Get();
    }
    ComPtr<IWICBitmapScaler> scaler;
    if (size != Point{crop.width(), crop.height()}) {
        const auto interpolation = size.x < crop.width() || size.y < crop.height()
            ? WICBitmapInterpolationModeFant : WICBitmapInterpolationModeCubic;
        if (FAILED(wic.CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(pixels, static_cast<UINT>(size.x), static_cast<UINT>(size.y), interpolation))) return {};
        pixels = scaler.Get();
    }
    Image image(size.x, size.y, 0);
    if (FAILED(pixels->CopyPixels(nullptr, static_cast<UINT>(size.x * 4), static_cast<UINT>(image.pixels().size_bytes()),
                                  reinterpret_cast<BYTE*>(image.pixels().data())))) return {};
    return image;
}

Point proxy_size(Point source) {
    if (std::max(source.x, source.y) <= proxy_limit) return source;
    const auto box = aspect_fit_rect({0, 0, proxy_limit, proxy_limit}, source);
    return {box.width(), box.height()};
}

Rect proxy_crop(Rect crop, Point full, Point proxy) {
    const auto scale = [](int position, int from, int to) {
        return static_cast<int>((static_cast<int64_t>(position) * to + from / 2) / from);
    };
    const int left = std::min(scale(crop.left, full.x, proxy.x), proxy.x - 1);
    const int top = std::min(scale(crop.top, full.y, proxy.y), proxy.y - 1);
    return {left, top, std::clamp(scale(crop.right, full.x, proxy.x), left + 1, proxy.x),
            std::clamp(scale(crop.bottom, full.y, proxy.y), top + 1, proxy.y)};
}
} // namespace

PreparedCollageSource prepare_collage_source(IWICImagingFactory& wic, CollageSource source, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    Point size{};
    Image preview;
    if (const auto& pending = source.pending_capture; pending && !pending->empty()) {
        size = {pending->width(), pending->height()};
        preview = sample_collage_image(*pending, pending->bounds(), proxy_size(size), stop);
    } else if (const auto frame = open_frame(wic, source.file, size)) {
        preview = sampled_frame(wic, *frame.Get(), size, {0, 0, size.x, size.y}, proxy_size(size));
    }
    return {std::move(source), size, std::move(preview)};
}

Image collage_source_pixels(IWICImagingFactory& wic, const PreparedCollageSource& source,
                            Rect crop, Point size, bool preview, std::stop_token stop) {
    if (stop.stop_requested() || source.preview.empty()) return {};
    if (preview) {
        const auto box = proxy_crop(crop, source.size, {source.preview.width(), source.preview.height()});
        return sample_collage_image(source.preview, box, size, stop);
    }
    if (const auto& pending = source.source.pending_capture; pending && !pending->empty())
        return sample_collage_image(*pending, crop, size, stop);
    Point current_size{};
    const auto frame = open_frame(wic, source.source.file, current_size);
    return frame && current_size == source.size ? sampled_frame(wic, *frame.Get(), current_size, crop, size) : Image{};
}

} // namespace wsnip::win
