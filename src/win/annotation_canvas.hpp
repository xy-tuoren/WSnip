#pragma once

#include "core/document.hpp"
#include "win/capture_watermark.hpp"

namespace wsnip::win {

struct AnnotationCanvas {
    std::shared_ptr<const Image> base;
    Rect region;
    Document document;
    int radius{};
    CaptureWatermark watermark;
    bool transformed{};

    bool needs_render() const {
        return region != base->bounds() || !document.marks().empty() || radius || !watermark.empty();
    }
    bool has_changes() const { return transformed || needs_render(); }
};

} // namespace wsnip::win
