#include "win/image_clipboard.hpp"
#include "win/wic_image_source.hpp"
#include "core/png_stream.hpp"

#include <psapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <thread>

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

void check_dib(const Image& image) {
    const auto dib = encode_clipboard_dib(image);
    check(dib && GlobalSize(dib.get()) >= sizeof(BITMAPV5HEADER) + image.pixels().size_bytes(), "DIB storage");
    const auto* header = static_cast<const BITMAPV5HEADER*>(GlobalLock(dib.get()));
    check(header != nullptr, "Read DIB contents");
    const auto* pixels = reinterpret_cast<const uint32_t*>(header + 1);
    bool exact = header->bV5Width == image.width() && header->bV5Height == -image.height() &&
                 header->bV5SizeImage == image.pixels().size_bytes() && header->bV5AlphaMask == 0xff000000u;
    for (const auto source : image.pixels()) {
        const auto alpha = source >> 24;
        auto expected = source;
        if (alpha && alpha < 255) {
            expected = alpha << 24;
            for (int shift : {0, 8, 16})
                expected |= std::min(255u, ((source >> shift) & 255u) * 255u / alpha) << shift;
        }
        if (*pixels++ != expected) { exact = false; break; }
    }
    GlobalUnlock(dib.get());
    check(exact, "DIBV5 is identical to scalar straight-alpha conversion");
}

void check_alpha() {
    Image table(256, 256);
    for (uint32_t a = 0; a <= 255; ++a) {
        for (uint32_t c = 0; c <= 255; ++c)
            table.row(static_cast<int>(a))[c] = (a << 24) | (c << 16) | ((255 - c) << 8) | ((c + 97) & 255);
    }
    check_dib(table);
    Image edges(1367, 9, 0xffeeddccu);
    for (auto i : {0, 4095, 4096, 8193, 12287, 12288, 12302})
        edges.pixels()[i] = 0x7f216648u;
    check_dib(edges);
}

// Do not write to the system clipboard. Request each format from the
// production OLE object, including a recipient that modifies its copy.
void check_offer(Image image, bool large) {
    const auto expected_stream = encode_clipboard_png(image);
    const Payload expected(expected_stream.Get());
    check((expected.bytes.size() > 8 * 1024 * 1024) == large, "Exercise both sides of the PNG cache limit");
    ComPtr<IDataObject> object;
    check(SUCCEEDED(make_image_clipboard_data(std::make_shared<const Image>(std::move(image)), object)),
          "Create the clipboard image offer");
    const auto png = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"PNG"));
    const auto file = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
    FORMATETC native{png, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    FORMATETC stream{file, nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM | TYMED_HGLOBAL};
    FORMATETC block{file, nullptr, DVASPECT_CONTENT, 0, TYMED_HGLOBAL};
    struct Medium {
        STGMEDIUM data{};
        ~Medium() { ReleaseStgMedium(&data); }
    } first, second, third;
    const auto compare = [&](HGLOBAL handle) {
        check(handle && GlobalSize(handle) >= expected.bytes.size(), "PNG block contains the complete file");
        auto* bytes = static_cast<BYTE*>(GlobalLock(handle));
        check(bytes != nullptr, "Access the consumer's PNG block");
        const bool exact = std::equal(expected.bytes.begin(), expected.bytes.end(), bytes);
        bytes[0] ^= 0xff;
        GlobalUnlock(handle);
        check(exact, "Mutating an earlier medium must not change a later PNG");
    };
    check(SUCCEEDED(object->GetData(&native, &first.data)) && first.data.tymed == TYMED_HGLOBAL, "Get native PNG");
    compare(first.data.hGlobal);
    check(SUCCEEDED(object->GetData(&stream, &second.data)) && second.data.tymed == TYMED_ISTREAM, "Get file stream");
    {
        const Payload contents(second.data.pstm);
        check(std::ranges::equal(contents.bytes, expected.bytes), "Virtual file has exact bytes and logical length");
    }
    BYTE value{};
    ULONG written{};
    check(SUCCEEDED(second.data.pstm->Write(&value, 1, &written)) && written == 1, "Change consumer stream");
    check(SUCCEEDED(object->GetData(&block, &third.data)) && third.data.tymed == TYMED_HGLOBAL, "Get file block");
    object.Reset();
    compare(third.data.hGlobal);
}

void check_clipboard() {
    check(!render_clipboard_png({}).memory && !encode_clipboard_dib({}), "Empty image has no clipboard bytes");
    check_offer(fixture(257, 493, true), false);
    Image noise(2048, 1536);
    uint32_t state = 0x13245ac7u;
    for (auto& pixel : noise.pixels()) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        pixel = 0xff000000u | state;
    }
    check_offer(std::move(noise), true);
}

void check_recording_files(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    const auto put = [](const fs::path& file, const std::string& data) {
        std::ofstream out(file, std::ios::binary);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        check(out.good(), "Create an isolated recording payload");
    };
    const auto read = [](const fs::path& file) {
        std::ifstream input(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    for (bool gif : {true, false}) {
        const auto ext = gif ? L".gif" : L".mp4";
        const auto source = folder / (std::wstring(L"session") + ext);
        const auto album = folder / L"测试保存" / L"clips";
        const auto target = default_recording_path(album, gif);
        check(target.parent_path() == album && target.extension() == ext, "Use the selected recording folder and format");
        fs::path saved;
        for (int i = 1; i <= 3; ++i) {
            const auto body = std::string("frame\0", 6) + std::to_string(i);
            put(source, body);
            const auto expected = i == 1 ? target : album / (target.stem().native() + L"-" + std::to_wstring(i) + ext);
            check(save_new_recording(source, target, saved) && saved == expected && !fs::exists(source) && read(saved) == body,
                  "Publish complete recordings using unique names on collisions");
        }
        check(read(target) == std::string("frame\0" "1", 7), "Preserve the earlier recording");
        std::array<fs::path, 8> results{};
        {
            std::vector<std::jthread> threads;
            for (size_t i = 0; i < results.size(); ++i) {
                const auto file = folder / (std::to_wstring(i) + ext);
                put(file, std::to_string(i));
                threads.emplace_back([&, file, i] { save_new_recording(file, target, results[i]); });
            }
        }
        for (size_t i = 0; i < results.size(); ++i)
            check(!results[i].empty() && read(results[i]) == std::to_string(i),
                  "Concurrent saves cannot replace one another");
        check(read(target) == std::string("frame\0" "1", 7), "Concurrent saves preserve the original");
        put(source, "keep");
        check(!save_new_recording(source, target / L"bad.mp4", saved) && saved.empty() && read(source) == "keep",
              "An unavailable folder leaves the source intact for Save As");
        check(!save_new_recording(source, target.filename(), saved) && saved.empty() && read(source) == "keep",
              "Never publish to the process working directory");
        check(!save_new_recording(source, source, saved) && saved.empty() && read(source) == "keep",
              "Never treat the temporary file as its own export");
        put(source, {});
        check(!save_new_recording(source, target, saved) && saved.empty() && fs::exists(source),
              "Do not publish an empty recording");
    }
}

void check_long_images() {
    namespace fs = std::filesystem;
    GUID id{};
    wchar_t name[40]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, static_cast<int>(std::size(name))),
          "Create a unique image export test name");
    const auto folder = fs::temp_directory_path() / name;
    check(fs::create_directory(folder), "Create a private image export directory");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code error; fs::remove_all(path, error); }
    } cleanup{folder};

    check_recording_files(folder);
    const auto jpg = folder / L"capture.jpg";
    const auto png = folder / L"capture.png";
    fs::path saved;
    check(save_image(Image(2, 3, 0xff123456u), ImageFormat::PNG, png), "Seed an existing PNG");
    check(save_image(Image(5, 65500, 0xff2568a9u), ImageFormat::JPEG, jpg, ExistingImage::Replace, 96, &saved) &&
          saved == jpg && load_image(saved).height() == 65500, "Keep the last supported JPEG size");
    check(save_image(Image(5, 65501, 0xffc65e73u), ImageFormat::JPEG, jpg, ExistingImage::Replace, 96, &saved) &&
          saved == folder / L"capture-2.png" && load_image(saved).height() == 65501 &&
          load_image(jpg).height() == 65500 && load_image(png).height() == 3,
          "An oversized JPEG must keep both the original JPEG and the unconfirmed PNG");
    check(quick_save_image(Image(131000, 7, 0xffa46f1eu), ImageFormat::JPEG, folder, L"scaled", 192, &saved) &&
          saved.extension() == L".jpg" && load_image(saved).width() == 65500,
          "Use the final display-scaled dimensions when choosing the file format");
    for (const bool tall : {false, true}) {
        auto image = fixture(tall ? 7 : 65537, tall ? 65537 : 7, true);
        check(save_image(image, ImageFormat::PNG, folder / L"long.png", ExistingImage::Replace, 96, &saved),
              "Export a long PNG in either orientation");
        const auto copy = load_image(saved);
        check(copy.width() == image.width() && copy.height() == image.height() &&
              std::ranges::equal(copy.pixels(), image.pixels()), "Every premultiplied pixel survives a long PNG round trip");
        const auto preview = load_image(saved, {320, 320});
        check(std::max(preview.width(), preview.height()) == 320, "Reopen a scaled preview of a long capture");
        const auto stream = encode_clipboard_png(image);
        check(stream && Payload(stream.Get()).bytes.size() == fs::file_size(saved),
              "The delayed clipboard encoder also supports long PNG images");
        const Image scaled(tall ? 8 : 131072, tall ? 131072 : 8, 0x80604020u);
        check(quick_save_image(scaled, ImageFormat::JPEG, folder, L"scaled", 192, &saved) &&
              saved.extension() == L".png", "Save an oversized JPEG as PNG after scaling");
        const auto fallback = load_image(saved);
        check(fallback.width() == scaled.width() / 2 && fallback.height() == scaled.height() / 2 &&
              std::ranges::all_of(fallback.pixels(), [](uint32_t pixel) { return pixel == 0x80604020u; }),
              "The PNG fallback retains alpha and the requested dimensions");
    }
    for (const auto& file : fs::directory_iterator(folder))
        check(file.path().extension() != L".tmp", "No staging files remain after export");
}

void check_png_stream() {
    const auto image = fixture(193, 217, true);
    size_t blocks{};
    const auto count = [&](std::span<const uint8_t> bytes) {
        ++blocks;
        return !bytes.empty() && bytes.size() <= 65536;
    };
    check(!write_png({}, {1, 1}, count) && !write_png(image, {1, 0}, count) &&
          !write_png(image, {194, 1}, count) && !blocks, "Reject invalid output sizes before writing the PNG header");
    check(write_png(image, {129, 145}, count) && blocks > 3, "Encode a fractionally scaled PNG in bounded blocks");
    for (size_t stop = 0; stop < blocks; ++stop) {
        size_t calls{};
        check(!write_png(image, {129, 145}, [&](std::span<const uint8_t>) { return calls++ < stop; }) &&
              calls == stop + 1, "Stop immediately if the destination rejects a PNG block");
    }
}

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
        check_alpha();
        check_png_stream();
        check_long_images();
        check_clipboard();
        for (auto size : {Point{1, 533}, Point{1297, 1}, Point{509, 569}, Point{97, 3251}, Point{4049, 103}}) {
            for (bool alpha : {false, true}) {
                auto image = fixture(size.x, size.y, alpha);
                const auto expected = reference_png(*wic.Get(), image);
                const auto actual = encode_clipboard_png(image);
                check(std::ranges::equal(Payload(expected.Get()).bytes, Payload(actual.Get()).bytes),
                      "The complete PNG and its metadata must match the full-bitmap encoder");
                check_scaled(*wic.Get(), image);
                check_dib(image);
            }
        }
        std::puts("WIC source bounds, 10 exact PNGs, 20 scaled comparisons, DIB alpha and independent OLE media passed");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Image export: %s\n", e.what());
        return 1;
    }
}
