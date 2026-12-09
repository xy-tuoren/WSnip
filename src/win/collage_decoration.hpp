#pragma once

#include "core/collage.hpp"
#include "win/graphics.hpp"

#include <string>

namespace wsnip::win {

enum class CollageBadge { None, Number, Comparison };
enum class CollageWatermark { None, Corner, Tiled };

struct CollageText {
    CollageBadge badge{CollageBadge::None};
    CollageWatermark watermark{CollageWatermark::None};
    std::wstring text;
    bool chinese{};
    bool active() const { return badge != CollageBadge::None || watermark != CollageWatermark::None; }
    bool operator==(const CollageText&) const = default;
};

bool decorate_collage(IWICImagingFactory& wic, Image& image, const CollagePlan& plan, const CollageOptions& options,
                      const CollageText& decoration, std::stop_token stop = {});

} // namespace wsnip::win
