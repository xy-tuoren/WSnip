#pragma once

#include "core/geometry.hpp"

namespace wsnip {

// Crops are half-open, top-down source pixels. NV12 needs even dimensions;
// the origin may be odd because cropping happens before chroma subsampling.
Rect clip_crop_rect(Point size, Rect requested, bool even);
Rect centered_clip_crop(Point size, Point aspect, bool even);
Rect resize_clip_crop(Point size, Rect initial, Handle handle, Point delta, Point aspect, bool even);
Rect draw_clip_crop(Point size, Point anchor, Point cursor, Point aspect, bool even);

} // namespace wsnip
