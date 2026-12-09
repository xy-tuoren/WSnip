#pragma once

#include "core/image.hpp"

#include <stop_token>
#include <string>

namespace wsnip {

inline constexpr int max_barcode_hits = 8;

struct BarcodeHit {
    Rect bounds;
    std::string payload;
    std::string format;
    bool qr{};
};

// Input and returned bounds use the original image's physical pixels.
std::vector<BarcodeHit> read_barcodes(const Image& image, Rect region, std::stop_token stop = {});

} // namespace wsnip
