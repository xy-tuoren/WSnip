#pragma once

#include "core/collage.hpp"
#include "win/image_io.hpp"

#include <memory>

namespace wsnip::win {

struct CollageSource {
    std::wstring name;
    std::filesystem::path file;
    std::shared_ptr<const Image> pending_capture;
};

struct PreparedCollageSource {
    CollageSource source;
    Point size;
    Image preview;
};

PreparedCollageSource prepare_collage_source(IWICImagingFactory& wic, CollageSource source, std::stop_token stop = {});
Image collage_source_pixels(IWICImagingFactory& wic, const PreparedCollageSource& source,
                            Rect crop, Point size, bool preview, std::stop_token stop = {});

} // namespace wsnip::win
