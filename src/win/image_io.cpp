#include "win/image_io.hpp"
#include "win/wic_image_source.hpp"
#include "core/png_stream.hpp"

#include <shlobj.h>
#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace wsnip::win {
namespace {
using Path = std::filesystem::path;
struct ComFree { void operator()(void* memory) const { CoTaskMemFree(memory); } };
using ShellName = std::unique_ptr<wchar_t, ComFree>;

const GUID& container(ImageFormat format) {
    switch (format) {
    case ImageFormat::JPEG: return GUID_ContainerFormatJpeg;
    case ImageFormat::BMP: return GUID_ContainerFormatBmp;
    case ImageFormat::TIFF: return GUID_ContainerFormatTiff;
    case ImageFormat::HEIC: case ImageFormat::AVIF: return GUID_ContainerFormatHeif;
    default: return GUID_ContainerFormatPng;
    }
}

constexpr ImageExportFormat export_formats[]{
    {ImageFormat::PNG, L"PNG", L"*.png"}, {ImageFormat::JPEG, L"JPEG", L"*.jpg;*.jpeg"},
    {ImageFormat::BMP, L"BMP", L"*.bmp"}, {ImageFormat::TIFF, L"TIFF", L"*.tiff;*.tif"},
    {ImageFormat::HEIC, L"HEIC", L"*.heic"}, {ImageFormat::AVIF, L"AVIF", L"*.avif"},
};

bool heif_format(ImageFormat format) {
    return format == ImageFormat::HEIC || format == ImageFormat::AVIF;
}

bool matches_heif_brand(IStream& stream, ImageFormat format) {
    std::array<uint8_t, 256> bytes{};
    ULONG count{};
    if (FAILED(stream.Seek({}, STREAM_SEEK_SET, nullptr)) ||
        FAILED(stream.Read(bytes.data(), static_cast<ULONG>(bytes.size()), &count)) || count < 16 ||
        std::memcmp(bytes.data() + 4, "ftyp", 4) != 0) return false;
    const auto box_size = (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) | (uint32_t(bytes[2]) << 8) | bytes[3];
    const auto matches = [&](const uint8_t* brand) {
        if (format == ImageFormat::AVIF) return std::memcmp(brand, "avif", 4) == 0;
        constexpr const char* hevc_brands[]{"heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs"};
        return std::ranges::any_of(hevc_brands, [brand](const char* value) { return std::memcmp(brand, value, 4) == 0; });
    };
    if (box_size < 16) return false;
    if (matches(bytes.data() + 8)) return true;
    const auto end = std::min<uint32_t>(box_size, count);
    for (uint32_t offset = 16; offset + 4 <= end; offset += 4) {
        if (matches(bytes.data() + offset)) return true;
    }
    return false;
}

// Move a completed file, reserving the final name atomically. Return the Win32 error
// so a recording from another volume can be staged there without touching the destination.
DWORD publish_file(const Path& source, const Path& preferred, bool replace, Path* saved) {
    auto candidate = preferred;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    for (unsigned index = 2;; ++index) {
        if (MoveFileExW(source.c_str(), candidate.c_str(), flags)) {
            if (saved) *saved = std::move(candidate);
            return ERROR_SUCCESS;
        }
        const auto error = GetLastError();
        if (replace || index > 1000 || (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS)) return error;
        candidate = preferred.parent_path() / (preferred.stem().native() + L"-" + std::to_wstring(index) + preferred.extension().native());
    }
}

bool publish_recording(const Path& source, const Path& destination, bool replace, Path& saved) {
    if (source.empty() || !source.is_absolute() || !destination.is_absolute() || destination.filename().empty()) return false;
    std::error_code error;
    if (source == destination || std::filesystem::equivalent(source, destination, error)) return false;
    if (!std::filesystem::is_regular_file(source, error) || !std::filesystem::file_size(source, error) || error) return false;
    if (!replace) {
        std::filesystem::create_directories(destination.parent_path(), error);
        if (error) return false;
    }
    const auto result = publish_file(source, destination, replace, &saved);
    if (result == ERROR_SUCCESS) return true;
    if (result != ERROR_NOT_SAME_DEVICE) return false;
    // Cross-volume moves must not leave a partially written movie at the final name.
    GUID id{};
    wchar_t suffix[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix)))) return false;
    const auto staging = destination.parent_path() / (std::wstring(L".wsnip-") + suffix + L".tmp");
    if (!CopyFileW(source.c_str(), staging.c_str(), TRUE)) {
        const auto code = GetLastError();
        if (code != ERROR_FILE_EXISTS && code != ERROR_ALREADY_EXISTS) DeleteFileW(staging.c_str());
        return false;
    }
    if (publish_file(staging, destination, replace, &saved) == ERROR_SUCCESS) return true;
    DeleteFileW(staging.c_str());
    return false;
}

std::wstring timestamp() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t date[64]{};
    swprintf_s(date, L"%04u%02u%02u-%02u%02u%02u-%03u", static_cast<unsigned>(time.wYear),
               static_cast<unsigned>(time.wMonth), static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
               static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond), static_cast<unsigned>(time.wMilliseconds));
    return date;
}

Image decode(IWICImagingFactory& wic, IWICBitmapDecoder& decoder, Point limit = {}) {
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT width{}, height{};
    if (FAILED(decoder.GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height))) return {};
    if (width == 0 || height == 0 || static_cast<uint64_t>(width) * height > Image::max_pixels) return {};
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic.CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
    IWICBitmapSource* source = converter.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (limit.x > 0 && limit.y > 0 && (width > static_cast<UINT>(limit.x) || height > static_cast<UINT>(limit.y))) {
        const auto fit = aspect_fit_rect({0, 0, limit.x, limit.y}, {static_cast<int>(width), static_cast<int>(height)});
        width = static_cast<UINT>(fit.width());
        height = static_cast<UINT>(fit.height());
        if (FAILED(wic.CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(source, width, height, WICBitmapInterpolationModeFant))) return {};
        source = scaler.Get();
    }
    Image result(static_cast<int>(width), static_cast<int>(height));
    if (FAILED(source->CopyPixels(nullptr, width * 4, static_cast<UINT>(result.pixels().size_bytes()),
                                     reinterpret_cast<BYTE*>(result.pixels().data())))) return {};
    return result;
}

void set_folder(IFileDialog& dialog, const Path& path) {
    ComPtr<IShellItem> folder;
    if (!path.empty() && SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&folder))))
        dialog.SetFolder(folder.Get());
}

Path dialog_result(IFileDialog& dialog, HRESULT* result = nullptr) {
    ComPtr<IShellItem> item;
    PWSTR path{};
    HRESULT status = dialog.GetResult(&item);
    if (SUCCEEDED(status)) status = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
    if (result) *result = status;
    if (FAILED(status)) return {};
    const ShellName scoped(path);
    return Path(path);
}

Image decode_clipboard_png(UINT format) {
    const auto png = GetClipboardData(format);
    if (!png) return {};
    const SIZE_T bytes = GlobalSize(png);
    if (!bytes || bytes > 512ull * 1024 * 1024) return {};
    const auto data = static_cast<const BYTE*>(GlobalLock(png));
    if (!data) return {};
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data, static_cast<UINT>(bytes)));
    GlobalUnlock(png);
    auto wic = imaging_factory();
    ComPtr<IWICBitmapDecoder> decoder;
    if (!wic || !stream ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) return {};
    return decode(*wic.Get(), *decoder.Get());
}

Image decode_clipboard_bitmap() {
    const auto bitmap = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    BITMAP original{};
    if (!bitmap || !GetObjectW(bitmap, sizeof(original), &original) || original.bmWidth <= 0 || original.bmHeight <= 0 ||
        static_cast<uint64_t>(original.bmWidth) * original.bmHeight > Image::max_pixels) return {};
    Image image(original.bmWidth, original.bmHeight);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = image.width();
    info.bmiHeader.biHeight = -image.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    const auto dc = GetDC(nullptr);
    if (!dc) return {};
    const auto rows = GetDIBits(dc, bitmap, 0, static_cast<UINT>(image.height()), image.pixels().data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (rows != image.height()) return {};
    image.make_opaque();
    return image;
}
} // namespace

const wchar_t* extension(ImageFormat format) {
    switch (format) {
    case ImageFormat::JPEG: return L"jpg";
    case ImageFormat::BMP: return L"bmp";
    case ImageFormat::TIFF: return L"tiff";
    case ImageFormat::HEIC: return L"heic";
    case ImageFormat::AVIF: return L"avif";
    default: return L"png";
    }
}

Path pictures_directory() {
    PWSTR home{};
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_DEFAULT, nullptr, &home))) {
        const ShellName scoped(home);
        return Path(home) / L"WSnip";
    }
    std::error_code error;
    return std::filesystem::temp_directory_path(error) / L"WSnip";
}

Path default_image_path(const Path& directory, const Image& image, ImageFormat format, std::wstring_view pattern) {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    return directory / image_filename(pattern, time, {image.width(), image.height()}, format, true);
}

namespace {
bool is_opaque(std::span<const uint32_t> pixels) {
    if (pixels.empty() || (pixels.front() >> 24) != 255) return false;
    uint32_t mask = 0xffffffffu;
    for (const auto pixel : pixels) mask &= pixel;
    return (mask >> 24) == 255;
}

uint32_t straight_bgra(uint32_t pixel) {
    const uint32_t alpha = pixel >> 24;
    if (!alpha || alpha == 255) return pixel;

    // Keep the exact floor of channel * 255 / alpha. Rounding the 16.16
    // scale up adds less than channel / 65536, smaller than 1 / alpha.
    static constexpr auto scale = [] {
        std::array<uint32_t, 256> table{};
        for (uint32_t a = 1; a < 256; ++a) table[a] = ((255u << 16) + a - 1) / a;
        return table;
    }();
    const auto straight = [&](int shift) {
        const auto channel = std::min((pixel >> shift) & 255u, alpha);
        return (channel * scale[alpha]) >> 16;
    };
    return (alpha << 24) | (straight(16) << 16) | (straight(8) << 8) | straight(0);
}

constexpr int jpeg_limit = 65500;
constexpr int wic_png_limit = 65535;

Point export_size(const Image& image, int resize_from_dpi) {
    const auto scale = [resize_from_dpi](int length) {
        return resize_from_dpi > 96 ? std::max(1, MulDiv(length, 96, resize_from_dpi)) : length;
    };
    return {scale(image.width()), scale(image.height())};
}

bool encode_at_display_scale(const Image& image, ImageFormat format, IStream& stream, int resize_from_dpi) {
    if (image.empty()) return false;
    const auto wic = imaging_factory();
    if (!wic) return false;
    const auto size = export_size(image, resize_from_dpi);
    if (format == ImageFormat::PNG && std::max(size.x, size.y) > wic_png_limit) {
        const auto write = [&](std::span<const uint8_t> bytes) {
            ULONG written{};
            return SUCCEEDED(stream.Write(bytes.data(), static_cast<ULONG>(bytes.size()), &written)) &&
                   written == bytes.size();
        };
        return write_png(image, size, write);
    }
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    const auto w = static_cast<UINT>(image.width());
    const auto h = static_cast<UINT>(image.height());
    if (FAILED(wic->CreateEncoder(container(format), nullptr, &encoder)) ||
        FAILED(encoder->Initialize(&stream, WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, &options))) return false;
    if (format == ImageFormat::JPEG && options) {
        PROPBAG2 property{};
        wchar_t quality[] = L"ImageQuality";
        property.pstrName = quality;
        VARIANT value{};
        value.vt = VT_R4;
        value.fltVal = 0.92f;
        options->Write(1, &property, &value);
    }
    if (heif_format(format)) {
        PROPBAG2 property{};
        wchar_t compression[] = L"HeifCompressionMethod";
        property.pstrName = compression;
        VARIANT value{};
        value.vt = VT_UI1;
        // WICHeifCompressionOption names are absent in some SDK headers.
        constexpr BYTE hevc = 2, av1 = 3;
        value.bVal = format == ImageFormat::HEIC ? hevc : av1;
        if (!options || FAILED(options->Write(1, &property, &value))) return false;
    }
    const bool resizing = size != Point{image.width(), image.height()};
    if (FAILED(frame->Initialize(options.Get())) || FAILED(frame->SetSize(size.x, size.y)) ||
        (resizing && FAILED(frame->SetResolution(96, 96)))) return false;
    auto pixel_format = format == ImageFormat::JPEG ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&pixel_format))) return false;
    // An opaque, native-size BGRA image is already in the encoder's
    // requested format. Avoid both an intermediate bitmap and a conversion.
    if (!resizing && pixel_format == GUID_WICPixelFormat32bppBGRA && !heif_format(format)) {
        const auto data = image.pixels();
        if (is_opaque(data)) {
            auto* bytes = reinterpret_cast<BYTE*>(const_cast<uint32_t*>(data.data()));
            return SUCCEEDED(frame->WritePixels(h, w * 4, static_cast<UINT>(data.size_bytes()), bytes)) &&
                   SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
        }
    }
    // Flatten premultiplied alpha onto white for opaque lossy JPEG export so rounded corners
    // and window shadows don't turn solid black (matching MSnip's flattenOntoWhite).
    Image flattened_jpeg;
    const Image* encode_source = &image;
    if (format == ImageFormat::JPEG && !is_opaque(image.pixels())) {
        flattened_jpeg = Image(image.width(), image.height(), 0xffffffffu);
        for (int y = 0; y < image.height(); ++y) {
            const uint32_t* src = image.row(y);
            uint32_t* dst = flattened_jpeg.row(y);
            for (int x = 0; x < image.width(); ++x) {
                const uint32_t p = src[x];
                const uint32_t a = (p >> 24) & 255u;
                if (a == 255u) {
                    dst[x] = p;
                } else {
                    const uint32_t inv = 255u - a;
                    const uint32_t r = std::min(255u, ((p >> 16) & 255u) + inv);
                    const uint32_t g = std::min(255u, ((p >> 8) & 255u) + inv);
                    const uint32_t b = std::min(255u, (p & 255u) + inv);
                    dst[x] = 0xff000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
        encode_source = &flattened_jpeg;
    }
    const auto source = WicImageSource::borrow(*encode_source);
    if (!source) return false;
    IWICBitmapSource* pixels = source.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (resizing) {
        // Filter premultiplied pixels before the format conversion so that a
        // translucent edge does not pick up the color of invisible pixels.
        if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(pixels, size.x, size.y, WICBitmapInterpolationModeFant))) return false;
        pixels = scaler.Get();
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(pixels, pixel_format, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    return SUCCEEDED(frame->WriteSource(converter.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
        SUCCEEDED(encoder->Commit()) && (!heif_format(format) || matches_heif_brand(stream, format));
}

bool probe_export(ImageFormat format) try {
    ComPtr<IStream> stream;
    // Encoder discovery can succeed even if the required Media Foundation
    // codec is missing. Verify an actual frame and the requested file type.
    return SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
        encode_at_display_scale(Image(256, 256, 0xff4183da), format, *stream.Get(), 96);
} catch (...) {
    return false;
}

} // namespace

ImageFormat effective_image_format(ImageFormat requested) {
    if (requested == ImageFormat::HEIC) {
        static const bool available = probe_export(ImageFormat::HEIC);
        if (!available) return ImageFormat::PNG;
    } else if (requested == ImageFormat::AVIF) {
        static const bool available = probe_export(ImageFormat::AVIF);
        if (!available) return ImageFormat::PNG;
    }
    return requested;
}

std::vector<ImageExportFormat> image_export_formats() {
    std::vector<ImageExportFormat> available;
    available.reserve(std::size(export_formats));
    for (const auto& item : export_formats) {
        if (effective_image_format(item.format) == item.format) available.push_back(item);
    }
    return available;
}

bool encode_image(const Image& image, ImageFormat format, IStream& stream) {
    return encode_at_display_scale(image, format, stream, 96);
}

bool save_image(const Image& image, ImageFormat format, const Path& path, ExistingImage existing, int resize_from_dpi,
                Path* saved) {
    if (image.empty() || path.empty()) return false;
    std::error_code error;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix)))) return false;
    const auto temporary = path.parent_path() / (std::wstring(L".wsnip-") + suffix + L".tmp");
    struct RemoveStage {
        const Path& path;
        bool moved{};
        ~RemoveStage() { if (!moved) DeleteFileW(path.c_str()); }
    } stage{temporary};

    const auto size = export_size(image, resize_from_dpi);
    const int longest = std::max(size.x, size.y);
    const bool lossy_oversized = (format == ImageFormat::JPEG && longest > jpeg_limit) ||
                                 (heif_format(format) && longest > 65535);
    const ImageFormat active_format = lossy_oversized ? ImageFormat::PNG : format;

    const auto try_encode = [&](ImageFormat target_format) {
        ComPtr<IStream> stream;
        const DWORD access = heif_format(target_format) ? STGM_READWRITE : STGM_WRITE;
        if (FAILED(SHCreateStreamOnFileEx(temporary.c_str(), access | STGM_SHARE_EXCLUSIVE | STGM_CREATE,
                                          FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &stream))) return false;
        const bool ok = encode_at_display_scale(image, target_format, *stream.Get(), resize_from_dpi) &&
            SUCCEEDED(stream->Commit(STGC_DEFAULT));
        stream.Reset();
        return ok;
    };

    if (!try_encode(active_format)) return false;

    Path target_path = path;
    ExistingImage target_existing = existing;
    if (lossy_oversized) {
        target_path.replace_extension(L".png");
        // Never silently overwrite an existing .png when Save As fell back from an oversized lossy format.
        if (target_path != path) target_existing = ExistingImage::KeepBoth;
    }

    stage.moved = publish_file(temporary, target_path, target_existing == ExistingImage::Replace, saved) == ERROR_SUCCESS;
    return stage.moved;
}

bool quick_save_image(const Image& image, ImageFormat format, const Path& folder, std::wstring_view pattern, int resize_from_dpi,
                      Path* saved) {
    if (!folder.is_absolute()) return false;
    format = effective_image_format(format);
    return save_image(image, format, default_image_path(folder, image, format, pattern), ExistingImage::KeepBoth, resize_from_dpi,
                      saved);
}

Image load_image(const Path& path, Point limit) {
    const auto wic = imaging_factory();
    ComPtr<IWICBitmapDecoder> decoder;
    if (!wic || FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnLoad, &decoder))) return {};
    return decode(*wic.Get(), *decoder.Get(), limit);
}

Path choose_image_destination(HWND owner, const Path& folder, ImageFormat& format, const wchar_t* title,
                              const wchar_t* name, HRESULT& status) {
    const auto entries = image_export_formats();
    format = effective_image_format(format);
    std::vector<COMDLG_FILTERSPEC> filters;
    filters.reserve(entries.size());
    UINT selected = 1;
    for (const auto& entry : entries) {
        filters.push_back({entry.name, entry.filter});
        if (entry.format == format) selected = static_cast<UINT>(filters.size());
    }
    ComPtr<IFileSaveDialog> dialog;
    if (FAILED(status = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(status = dialog->SetTitle(title)) ||
        FAILED(status = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_STRICTFILETYPES)) ||
        FAILED(status = dialog->SetFileTypes(static_cast<UINT>(filters.size()), filters.data())) ||
        FAILED(status = dialog->SetFileTypeIndex(selected)) ||
        FAILED(status = dialog->SetFileName(name)) || FAILED(status = dialog->SetDefaultExtension(extension(format)))) return {};
    set_folder(*dialog.Get(), folder);
    if (FAILED(status = dialog->Show(owner)) || FAILED(status = dialog->GetFileTypeIndex(&selected))) return {};
    if (selected < 1 || selected > filters.size()) { status = E_INVALIDARG; return {}; }
    format = entries[selected - 1].format;
    return dialog_result(*dialog.Get(), &status);
}

bool save_dialog(HWND owner, const Image& image, const Path& folder, ImageFormat format, bool chinese,
                 std::wstring_view pattern, int resize_from_dpi, Path* saved) {
    HRESULT status{};
    SYSTEMTIME time{};
    GetLocalTime(&time);
    const auto name = Path(image_filename(pattern, time, {image.width(), image.height()}, format)).stem();
    const auto path = choose_image_destination(owner, folder, format, chinese ? L"保存截图" : L"Save screenshot", name.c_str(), status);
    if (status == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return true;
    return SUCCEEDED(status) && save_image(image, format, path, ExistingImage::Replace, resize_from_dpi, saved);
}

Path choose_folder(HWND owner, const Path& initial, bool chinese) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    dialog->SetTitle(chinese ? L"选择截图保存位置" : L"Choose a screenshot folder");
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    set_folder(*dialog.Get(), initial);
    if (FAILED(dialog->Show(owner))) return {};
    return dialog_result(*dialog.Get());
}

Path choose_dictionary_file(HWND owner, bool chinese) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    const COMDLG_FILTERSPEC filter{chinese ? L"UTF-8 词典" : L"UTF-8 dictionary", L"*.tsv;*.txt"};
    if (FAILED(dialog->SetTitle(chinese ? L"选择本地词典" : L"Choose a local dictionary")) ||
        FAILED(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST)) ||
        FAILED(dialog->SetFileTypes(1, &filter)) || FAILED(dialog->Show(owner))) return {};
    return dialog_result(*dialog.Get());
}

Path choose_recording_destination(HWND owner, const Path& folder, bool gif, bool chinese, HRESULT& status) {
    ComPtr<IFileSaveDialog> dialog;
    status = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(status)) return {};
    const COMDLG_FILTERSPEC filter = gif ? COMDLG_FILTERSPEC{L"GIF", L"*.gif"} : COMDLG_FILTERSPEC{L"MP4", L"*.mp4"};
    if (FAILED(status = dialog->SetTitle(chinese ? L"保存录屏" : L"Save recording")) ||
        FAILED(status = dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST | FOS_STRICTFILETYPES)) ||
        FAILED(status = dialog->SetFileTypes(1, &filter)) || FAILED(status = dialog->SetFileTypeIndex(1)) ||
        FAILED(status = dialog->SetFileName((L"WSnip-" + timestamp()).c_str())) ||
        FAILED(status = dialog->SetDefaultExtension(gif ? L"gif" : L"mp4"))) return {};
    set_folder(*dialog.Get(), folder);
    status = dialog->Show(owner);
    return SUCCEEDED(status) ? dialog_result(*dialog.Get(), &status) : Path{};
}

Path default_recording_path(const Path& folder, bool gif) {
    return folder / (L"WSnip-" + timestamp() + (gif ? L".gif" : L".mp4"));
}

bool save_new_recording(const Path& recording, const Path& preferred, Path& saved) {
    saved.clear();
    return publish_recording(recording, preferred, false, saved);
}

bool save_recording_dialog(HWND owner, const Path& recording, const Path& folder, bool gif, bool chinese, Path& saved) {
    saved.clear();
    if (recording.empty()) return false;
    HRESULT status{};
    auto path = choose_recording_destination(owner, folder, gif, chinese, status);
    if (path.empty()) return status == HRESULT_FROM_WIN32(ERROR_CANCELLED);
    return publish_recording(recording, path, true, saved);
}

ComPtr<IStream> encode_clipboard_png(const Image& image) {
    ComPtr<IStream> result;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &result)) || !encode_image(image, ImageFormat::PNG, *result.Get())) return {};
    return result;
}

ClipboardPng render_clipboard_png(const Image& image) {
    // FALSE lets us pass the encoder's movable block to the paste target.
    // On all exits, retrieve the final handle before releasing the stream.
    struct Transfer {
        ComPtr<IStream> stream;
        ClipboardMemory take() noexcept {
            HGLOBAL memory{};
            GetHGlobalFromStream(stream.Get(), &memory);
            stream.Reset();
            return ClipboardMemory(memory);
        }
        ~Transfer() { if (stream) take(); }
    } transfer;
    STATSTG stats{};
    if (FAILED(CreateStreamOnHGlobal(nullptr, FALSE, &transfer.stream)) ||
        !encode_image(image, ImageFormat::PNG, *transfer.stream.Get()) ||
        FAILED(transfer.stream->Stat(&stats, STATFLAG_NONAME))) return {};
    auto memory = transfer.take();
    const auto length = static_cast<size_t>(stats.cbSize.QuadPart);
    if (!memory || !length || length > GlobalSize(memory.get())) return {};
    return {std::move(memory), length};
}

ClipboardMemory encode_clipboard_dib(const Image& image) {
    if (image.empty()) return {};
    const auto pixel_bytes = image.pixels().size_bytes();
    ClipboardMemory dib(GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + pixel_bytes));
    if (!dib) return {};
    auto data = static_cast<BYTE*>(GlobalLock(dib.get()));
    if (!data) return {};
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = image.width();
    header.bV5Height = -image.height();
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5SizeImage = static_cast<DWORD>(pixel_bytes);
    header.bV5RedMask = 0x00ff0000;
    header.bV5GreenMask = 0x0000ff00;
    header.bV5BlueMask = 0x000000ff;
    header.bV5AlphaMask = 0xff000000;
    header.bV5CSType = LCS_sRGB;
    header.bV5Intent = LCS_GM_IMAGES;
    std::memcpy(data, &header, sizeof(header));
    auto output = reinterpret_cast<uint32_t*>(data + sizeof(header));
    // Most screenshots need no conversion. Check small blocks so a single
    // translucent edge does not force scalar conversion of the entire image.
    auto pixels = image.pixels();
    while (!pixels.empty()) {
        const auto chunk = pixels.first(std::min<size_t>(pixels.size(), 4096));
        if (is_opaque(chunk)) std::memcpy(output, chunk.data(), chunk.size_bytes());
        else std::transform(chunk.begin(), chunk.end(), output, straight_bgra);
        output += chunk.size();
        pixels = pixels.subspan(chunk.size());
    }
    GlobalUnlock(dib.get());
    return dib;
}

ClipboardMemory encode_clipboard_dib_classic(const Image& image) {
    if (image.empty()) return {};
    const auto pixel_bytes = image.pixels().size_bytes();
    ClipboardMemory dib(GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixel_bytes));
    if (!dib) return {};
    auto* data = static_cast<BYTE*>(GlobalLock(dib.get()));
    if (!data) return {};
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = image.width();
    header.biHeight = image.height(); // Standard bottom-up DIB for broadest legacy/WinForms/WPF compatibility.
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(pixel_bytes);
    std::memcpy(data, &header, sizeof(header));
    auto* output = reinterpret_cast<uint32_t*>(data + sizeof(header));
    const int width = image.width();
    const int height = image.height();
    for (int y = height - 1; y >= 0; --y) {
        const auto row = std::span(image.row(y), static_cast<size_t>(width));
        if (is_opaque(row)) std::memcpy(output, row.data(), row.size_bytes());
        else std::transform(row.begin(), row.end(), output, straight_bgra);
        output += width;
    }
    GlobalUnlock(dib.get());
    return dib;
}

HBITMAP create_clipboard_bitmap(const Image& image) {
    if (image.empty()) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width();
    info.bmiHeader.biHeight = -image.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    const auto screen_dc = GetDC(nullptr);
    if (!screen_dc) return nullptr;
    std::vector<uint32_t> straight;
    const void* bits = image.pixels().data();
    if (!is_opaque(image.pixels())) {
        straight.resize(image.pixels().size());
        std::transform(image.pixels().begin(), image.pixels().end(), straight.begin(), straight_bgra);
        bits = straight.data();
    }
    const HBITMAP bitmap = CreateDIBitmap(screen_dc, &info.bmiHeader, CBM_INIT, bits, &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen_dc);
    return bitmap;
}

bool copy_image(HWND owner, const Image& image) {
    auto dib = encode_clipboard_dib(image);
    if (!dib) return false;
    const auto png_format = RegisterClipboardFormatW(L"PNG");
    auto png = png_format ? render_clipboard_png(image) : ClipboardPng{};
    OpenedClipboard clipboard(owner, OpenedClipboard::Access::Write);
    if (!clipboard.open || !EmptyClipboard() || !publish_clipboard_format(CF_DIBV5, dib)) return false;
    if (png.memory) publish_clipboard_format(png_format, png.memory);
    return true;
}

Image paste_image(HWND owner) {
    OpenedClipboard clipboard(owner, OpenedClipboard::Access::Read);
    if (!clipboard.open) return {};
    const auto format = RegisterClipboardFormatW(L"PNG");
    auto image = format ? decode_clipboard_png(format) : Image{};
    if (image.empty()) return decode_clipboard_bitmap();
    return image;
}

} // namespace wsnip::win
