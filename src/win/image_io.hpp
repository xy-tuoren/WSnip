#pragma once

#include "win/clipboard_memory.hpp"
#include "win/graphics.hpp"

#include <filesystem>

namespace wsnip::win {

enum class ImageFormat { PNG, JPEG, BMP, TIFF, HEIC, AVIF };
enum class ExistingImage { Replace, KeepBoth };
inline constexpr size_t image_template_limit = 100;
inline constexpr auto default_image_template = L"WSnip-{date}-{time}-{SSS}-{w}x{h}";

const wchar_t* extension(ImageFormat format);
struct ImageExportFormat {
    ImageFormat format;
    const wchar_t* name;
    const wchar_t* filter;
};
std::vector<ImageExportFormat> image_export_formats();
ImageFormat effective_image_format(ImageFormat requested);
std::wstring image_filename(std::wstring_view pattern, SYSTEMTIME time, Point size, ImageFormat format,
                            bool add_milliseconds = false);
std::filesystem::path pictures_directory();
std::filesystem::path default_image_path(const std::filesystem::path& directory, const Image& image, ImageFormat format,
                                         std::wstring_view pattern = {});
bool encode_image(const Image& image, ImageFormat format, IStream& stream);
bool save_image(const Image& image, ImageFormat format, const std::filesystem::path& path,
                ExistingImage existing = ExistingImage::Replace, int resize_from_dpi = 96,
                std::filesystem::path* saved = nullptr);
bool quick_save_image(const Image& image, ImageFormat format, const std::filesystem::path& folder, std::wstring_view pattern,
                      int resize_from_dpi = 96, std::filesystem::path* saved = nullptr);
Image load_image(const std::filesystem::path& path, Point limit = {});
std::filesystem::path choose_image_destination(HWND owner, const std::filesystem::path& folder, ImageFormat& format,
                                                const wchar_t* title, const wchar_t* name, HRESULT& status);
bool save_dialog(HWND owner, const Image& image, const std::filesystem::path& folder, ImageFormat format, bool chinese,
                 std::wstring_view pattern = {}, int resize_from_dpi = 96, std::filesystem::path* saved = nullptr);
std::filesystem::path choose_recording_destination(HWND owner, const std::filesystem::path& folder, bool gif, bool chinese, HRESULT& status);
std::filesystem::path default_recording_path(const std::filesystem::path& folder, bool gif);
bool save_new_recording(const std::filesystem::path& recording, const std::filesystem::path& preferred,
                        std::filesystem::path& saved);
bool save_recording_dialog(HWND owner, const std::filesystem::path& recording, const std::filesystem::path& folder,
                           bool gif, bool chinese, std::filesystem::path& saved);
std::filesystem::path choose_folder(HWND owner, const std::filesystem::path& initial, bool chinese);
std::filesystem::path choose_dictionary_file(HWND owner, bool chinese);
ComPtr<IStream> encode_clipboard_png(const Image& image);
struct ClipboardPng {
    ClipboardMemory memory;
    size_t length{}; // Logical file size, which can be smaller than GlobalSize.
};
ClipboardPng render_clipboard_png(const Image& image);
ClipboardMemory encode_clipboard_dib(const Image& image);
ClipboardMemory encode_clipboard_dib_classic(const Image& image);
HBITMAP create_clipboard_bitmap(const Image& image);
bool copy_image(HWND owner, const Image& image);
Image paste_image(HWND owner);

} // namespace wsnip::win
