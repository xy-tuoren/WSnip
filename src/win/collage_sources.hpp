#pragma once

#include "core/collage.hpp"
#include "win/image_io.hpp"

#include <memory>

namespace wsnip::win {

struct CollageSource {
    std::wstring name;
    std::filesystem::path file;
    std::shared_ptr<const Image> pixels;
    std::wstring note{};
    bool chinese{};
};

struct PreparedCollageSource {
    CollageSource source;
    Point size;
    Image preview;
    std::shared_ptr<const PreparedCollageSource> original{};
};

PreparedCollageSource prepare_collage_source(IWICImagingFactory& wic, CollageSource source, std::stop_token stop = {});
Image collage_preview_pixels(const PreparedCollageSource& source, Rect crop, Point size, std::stop_token stop = {});
Image collage_source_pixels(IWICImagingFactory& wic, const PreparedCollageSource& source,
                            Rect crop, Point size, std::stop_token stop = {});
std::vector<std::filesystem::path> choose_collage_files(HWND owner, const wchar_t* title, bool chinese, HRESULT& result);

} // namespace wsnip::win
