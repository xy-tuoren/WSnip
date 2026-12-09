#include "core/barcode.hpp"

#include <ReadBarcode.h>

#include <cmath>
#include <tuple>

namespace wsnip {
namespace {
constexpr int max_scan_side = 2048;
constexpr int max_scan_pixels = 1920 * 1080;

Point scan_size(Rect region) {
    const auto width = static_cast<double>(region.width());
    const auto height = static_cast<double>(region.height());
    const auto ratio = std::min({1.0, max_scan_side / std::max(width, height),
                                std::sqrt(max_scan_pixels / (width * height))});
    return {std::max(1, static_cast<int>(width * ratio)), std::max(1, static_cast<int>(height * ratio))};
}

Rect source_bounds(const ZXing::Position& position, Rect region, Point size) {
    Rect found{size.x, size.y, 0, 0};
    for (const auto p : position) {
        found.left = std::min(found.left, p.x);
        found.right = std::max(found.right, p.x + 1);
        found.top = std::min(found.top, p.y);
        found.bottom = std::max(found.bottom, p.y + 1);
    }
    found = intersect(found, {0, 0, size.x, size.y});
    if (found.empty()) return {};
    const auto lower = [](int value, int extent, int samples) {
        return static_cast<int>(int64_t{value} * extent / samples);
    };
    const auto upper = [](int value, int extent, int samples) {
        return static_cast<int>((int64_t{value} * extent + samples - 1) / samples);
    };
    return Rect{lower(found.left, region.width(), size.x), lower(found.top, region.height(), size.y),
                upper(found.right, region.width(), size.x), upper(found.bottom, region.height(), size.y)}
        .offset(region.left, region.top);
}

std::vector<BarcodeHit> read_region(const Image& image, Rect region, std::stop_token stop) {
    region = intersect(region, image.bounds());
    if (image.empty() || region.width() < 16 || region.height() < 16 || stop.stop_requested()) return {};
    const auto size = scan_size(region);
    if (size.x < 16 || size.y < 16) return {};
    const auto* pixels = reinterpret_cast<const uint8_t*>(image.row(region.top) + region.left);
    auto view = ZXing::ImageView(pixels, region.width(), region.height(), ZXing::ImageFormat::BGRA,
                                 image.width() * static_cast<int>(sizeof(uint32_t)));
    std::vector<uint8_t> luminance;
    if (size != Point{region.width(), region.height()}) {
        luminance.resize(static_cast<size_t>(size.x) * size.y);
        std::vector<int> columns(static_cast<size_t>(size.x));
        for (int x = 0; x < size.x; ++x)
            columns[x] = region.left + static_cast<int>((2ll * x + 1) * region.width() / (2ll * size.x));
        for (int y = 0; y < size.y; ++y) {
            if (stop.stop_requested()) return {};
            const auto* source = image.row(region.top + static_cast<int>((2ll * y + 1) * region.height() / (2ll * size.y)));
            auto* target = luminance.data() + static_cast<size_t>(y) * size.x;
            for (int x = 0; x < size.x; ++x) {
                const auto pixel = source[columns[x]];
                target[x] = ZXing::RGBToLum((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255);
            }
        }
        view = ZXing::ImageView(luminance.data(), size.x, size.y, ZXing::ImageFormat::Lum);
    }
    using Format = ZXing::BarcodeFormat;
    const auto options = ZXing::ReaderOptions()
        .formats(Format::QRCode | Format::EAN13 | Format::EAN8 | Format::UPCE | Format::UPCA |
                 Format::Code128 | Format::Code39 | Format::DataMatrix | Format::Aztec | Format::PDF417)
        .maxNumberOfSymbols(max_barcode_hits)
        .tryDownscale(false)
        .textMode(ZXing::TextMode::Plain);
    if (stop.stop_requested()) return {};
    auto decoded = ZXing::ReadBarcodes(view, options);
    if (stop.stop_requested()) return {};
    std::vector<BarcodeHit> hits;
    hits.reserve(decoded.size());
    for (const auto& code : decoded) {
        if (!code.isValid()) continue;
        const auto bounds = source_bounds(code.position(), region, size);
        auto text = code.format() == Format::UPCE ? code.extra(ZXing::BarcodeExtra::UPCE) : std::string{};
        if (text.empty()) text = code.text();
        if (bounds.empty() || text.empty() || text.find('\0') != std::string::npos) continue;
        hits.push_back({bounds, std::move(text), ZXing::ToString(code.format()), code.format() <= Format::QRCode});
        if (hits.size() == max_barcode_hits) break;
    }
    std::sort(hits.begin(), hits.end(), [](const BarcodeHit& a, const BarcodeHit& b) {
        return std::tie(a.bounds.top, a.bounds.left) < std::tie(b.bounds.top, b.bounds.left);
    });
    return hits;
}

} // namespace

std::vector<BarcodeHit> read_barcodes(const Image& image, Rect region, std::stop_token stop) {
    region = intersect(region, image.bounds());
    const bool vertical = region.height() > region.width();
    const int along = vertical ? region.height() : region.width();
    const int across = vertical ? region.width() : region.height();
    if (along <= max_scan_side || along < 3LL * across) return read_region(image, region, stop);

    // Long screenshots need overlapping strips to preserve the module size of small codes.
    constexpr int max_strips = 20;
    constexpr int overlap = 192;
    const int span = std::max(max_scan_side - 2 * overlap, (along + max_strips - 1) / max_strips);
    const auto piece = [region, vertical](int first, int last) {
        return vertical ? Rect{region.left, region.top + first, region.right, region.top + last}
                        : Rect{region.left + first, region.top, region.left + last, region.bottom};
    };
    std::vector<BarcodeHit> hits;
    for (int head = 0; head < along; head += span) {
        if (stop.stop_requested()) return {};
        const int tail = std::min(along, head + span);
        const auto owned = piece(head, tail);
        auto codes = read_region(image, piece(std::max(0, head - overlap), std::min(along, tail + overlap)), stop);
        for (auto& code : codes) {
            if (!owned.contains(handle_point(code.bounds, Handle::None))) continue;
            hits.push_back(std::move(code));
            if (hits.size() == max_barcode_hits) return hits;
        }
    }
    if (stop.stop_requested()) return {};
    return hits;
}

} // namespace wsnip
