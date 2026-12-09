#pragma once

#include "core/image.hpp"

namespace wsnip {

// Find a closed region under point without allocating or copying any pixels.
// Returns an empty rectangle when the outline cannot be verified.
Rect visual_snap_rect(const Image& image, Rect scope, Point point, int dpi = 96);

// Remember verified nested regions within one native control or window.
class VisualSnapTrail {
public:
    Rect resolve(Rect scope, Point point, Rect verified = {});
    void reset() { scope_ = {}; count_ = 0; }

private:
    Rect scope_;
    std::array<Rect, 8> regions_{};
    size_t count_{};
};

} // namespace wsnip
