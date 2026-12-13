#include "win/image_io.hpp"
#include "win/wic_image_source.hpp"

#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace wsnip;
using namespace wsnip::win;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

Image fixture(int width, int height, bool translucent) {
    Image image(width, height);
    for (int y = 0; y < height; ++y) {
        auto* row = image.row(y);
        for (int x = 0; x < width; ++x) {
            const uint32_t a = translucent && (x / 97 + y / 59) % 3 ? (x * 31u + y * 73u) & 255 : 255;
            const uint32_t color = (x / 9 + 3 * y) % 13 < 5 ? 0x31476cu : 0xf7f3d9u;
            const auto channel = [&](int bit) { return ((((color >> bit) & 255) * a + 127) / 255) << bit; };
            row[x] = (a << 24) | channel(16) | channel(8) | channel(0);
        }
    }
    return image;
}

ComPtr<IWICBitmap> bitmap(IWICImagingFactory& wic, Image& image) {
    ComPtr<IWICBitmap> source;
    check(SUCCEEDED(wic.CreateBitmapFromMemory(image.width(), image.height(), GUID_WICPixelFormat32bppPBGRA,
          image.width() * 4, static_cast<UINT>(image.pixels().size_bytes()), reinterpret_cast<BYTE*>(image.row(0)),
          &source)), "Create WIC reference bitmap");
    return source;
}

void check_source(IWICImagingFactory& wic) {
    const Image empty;
    check(!WicImageSource::borrow(empty), "Do not expose an empty image");
    auto image = fixture(157, 95, true);
    const auto view = WicImageSource::borrow(image);
    const auto reference = bitmap(wic, image);
    UINT width{}, height{};
    GUID format{};
    double dx{}, dy{}, rx{}, ry{};
    check(view && SUCCEEDED(view->GetSize(&width, &height)) && width == 157 && height == 95 &&
          SUCCEEDED(view->GetPixelFormat(&format)) && format == GUID_WICPixelFormat32bppPBGRA &&
          SUCCEEDED(view->GetResolution(&dx, &dy)) && SUCCEEDED(reference->GetResolution(&rx, &ry)) &&
          dx == rx && dy == ry, "Preserve native size, premultiplied alpha and unspecified DPI");
    constexpr WICRect area{8, 6, 107, 53};
    constexpr UINT row = 4 * area.Width, stride = row + 17;
    constexpr UINT size = stride * (area.Height - 1) + row;
    std::array<BYTE, size + 1> data;
    data.fill(0x42);
    check(SUCCEEDED(view->CopyPixels(&area, stride, size, data.data())), "Read a tile into an unaligned stride");
    for (int y = 0; y < area.Height; ++y) {
        const auto* start = data.data() + y * stride;
        const auto* end = y + 1 == area.Height ? data.data() + data.size() : start + stride;
        check(!std::memcmp(start, image.row(area.Y + y) + area.X, row) &&
              std::all_of(start + row, end, [](BYTE value) { return value == 0x42; }), "Do not write the caller's padding");
    }
    const auto before = data;
    for (const WICRect invalid : {WICRect{-1, 0, 1, 1}, WICRect{0, 0, 0, 1}, WICRect{156, 94, 2, 1},
                                  WICRect{1, INT_MAX, 1, 1}, WICRect{0, 0, INT_MAX, INT_MAX}})
        check(FAILED(view->CopyPixels(&invalid, stride, size, data.data())), "Reject invalid source rectangles");
    check(FAILED(view->CopyPixels(&area, row - 1, size, data.data())) &&
          FAILED(view->CopyPixels(&area, stride, size - 1, data.data())) &&
          FAILED(view->CopyPixels(&area, UINT_MAX, UINT_MAX, data.data())) &&
          FAILED(view->CopyPixels(&area, stride, size, nullptr)) && data == before,
          "Reject a short row, truncated buffer or overflowing stride before writing");
    image.row(0)[0] = 0xffa67b32u;
    Image full(image.width(), image.height());
    check(SUCCEEDED(view->CopyPixels(nullptr, width * 4, static_cast<UINT>(full.pixels().size_bytes()),
                                    reinterpret_cast<BYTE*>(full.row(0)))) &&
          std::ranges::equal(full.pixels(), image.pixels()), "The view reads the original pixels on demand");
}

// Compare the two WIC inputs with the same premultiplied resampling
// and format conversion used for 150% and 200% captures.
void check_scaled(IWICImagingFactory& wic, Image& original) {
    const auto reference = bitmap(wic, original);
    const auto view = WicImageSource::borrow(original);
    for (const int dpi : {144, 192}) {
        const int width = std::max(1, MulDiv(original.width(), 96, dpi));
        const int height = std::max(1, MulDiv(original.height(), 96, dpi));
        const auto scaled = [&](IWICBitmapSource* source) {
            ComPtr<IWICBitmapScaler> scaler;
            ComPtr<IWICFormatConverter> converter;
            Image image(width, height);
            check(SUCCEEDED(wic.CreateBitmapScaler(&scaler)) &&
                  SUCCEEDED(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant)) &&
                  SUCCEEDED(wic.CreateFormatConverter(&converter)) &&
                  SUCCEEDED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                                  nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                  SUCCEEDED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(image.pixels().size_bytes()),
                                                  reinterpret_cast<BYTE*>(image.row(0)))), "Scale and convert the input");
            return image;
        };
        const auto actual = scaled(view.Get());
        const auto expected = scaled(reference.Get());
        check(std::ranges::equal(actual.pixels(), expected.pixels()), "Preserve every scaled pixel at translucent edges");
    }
}

// This is the previous PNG path. Run it in its own process for memory measurements.
ComPtr<IStream> reference_png(IWICImagingFactory& wic, Image& image) {
    auto source = bitmap(wic, image);
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    ComPtr<IWICFormatConverter> converter;
    auto format = GUID_WICPixelFormat32bppBGRA;
    check(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
          SUCCEEDED(wic.CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
          SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
          SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) && SUCCEEDED(frame->Initialize(options.Get())) &&
          SUCCEEDED(frame->SetSize(image.width(), image.height())) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
          SUCCEEDED(wic.CreateFormatConverter(&converter)) &&
          SUCCEEDED(converter->Initialize(source.Get(), format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
          SUCCEEDED(frame->WriteSource(converter.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
          SUCCEEDED(encoder->Commit()), "Encode reference PNG");
    return stream;
}

struct Payload {
    HGLOBAL memory{};
    std::span<const BYTE> bytes;
    explicit Payload(IStream* stream) {
        STATSTG info{};
        check(stream && SUCCEEDED(stream->Stat(&info, STATFLAG_NONAME)) &&
              SUCCEEDED(GetHGlobalFromStream(stream, &memory)) && info.cbSize.QuadPart &&
              info.cbSize.QuadPart <= GlobalSize(memory), "Read the PNG stream length");
        const auto data = static_cast<const BYTE*>(GlobalLock(memory));
        check(data != nullptr, "Lock the encoded PNG");
        bytes = {data, static_cast<size_t>(info.cbSize.QuadPart)};
    }
    Payload(const Payload&) = delete;
    ~Payload() { GlobalUnlock(memory); }
};

void benchmark(IWICImagingFactory& wic, bool translucent, bool copied) {
    auto image = fixture(2560, 21600, translucent);
    const auto peak = [] {
        PROCESS_MEMORY_COUNTERS counters{};
        check(GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)), "Read the process working set");
        return counters.PeakWorkingSetSize / 1048576.0;
    };
    const auto before = peak();
    const auto start = std::chrono::steady_clock::now();
    const auto stream = copied ? reference_png(wic, image) : encode_clipboard_png(image);
    const auto duration = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    const auto after = peak();
    const Payload png(stream.Get());
    uint64_t hash = 14695981039346656037ull;
    for (const auto value : png.bytes) hash = (hash ^ value) * 1099511628211ull;
    std::printf("PNG %s %s 2560x21600 peak %.2f -> %.2f MiB, %.3f ms, bytes=%zu hash=%016llx\n",
                translucent ? "alpha" : "opaque", copied ? "bitmap" : "direct", before, after, duration.count(),
                png.bytes.size(), static_cast<unsigned long long>(hash));
}
} // namespace

int main(int argc, char** argv) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
    struct Com { ~Com() { CoUninitialize(); } } com;
    try {
        const auto wic = imaging_factory();
        check(wic != nullptr, "Open Windows Imaging Component");
        if (argc == 4 && std::string_view(argv[1]) == "--benchmark") {
            const std::string_view kind = argv[2], path = argv[3];
            if ((kind != "alpha" && kind != "opaque") || (path != "bitmap" && path != "direct")) return 2;
            benchmark(*wic.Get(), kind == "alpha", path == "bitmap");
            return 0;
        }
        if (argc != 1) return 2;
        check_source(*wic.Get());
        for (auto size : {Point{1, 533}, Point{1297, 1}, Point{509, 569}, Point{97, 3251}, Point{4049, 103}}) {
            for (bool alpha : {false, true}) {
                auto image = fixture(size.x, size.y, alpha);
                const auto expected = reference_png(*wic.Get(), image);
                const auto actual = encode_clipboard_png(image);
                check(std::ranges::equal(Payload(expected.Get()).bytes, Payload(actual.Get()).bytes),
                      "The complete PNG and its metadata must match the full-bitmap encoder");
                check_scaled(*wic.Get(), image);
            }
        }
        std::puts("WIC source bounds, 10 exact PNGs and 20 scaled alpha comparisons passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Image export: %s\n", e.what());
        return 1;
    }
}
