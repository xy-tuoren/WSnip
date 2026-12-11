#pragma once
#include "core/image.hpp"
#include <cstdint>

inline uint64_t wheel_frame_digest(const wsnip::Image& frame, wsnip::Rect region) {
    uint64_t hash = 14695981039346656037ull;
    for (int y = region.top + 1; y < region.bottom; y += 7) {
        for (int x = region.left + 1; x < region.right; x += 5) {
            hash ^= frame.row(y)[x];
            hash *= 1099511628211ull;
        }
    }
    return hash;
}
