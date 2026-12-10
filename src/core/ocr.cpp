#include "core/ocr.hpp"

#include <cmath>

namespace wsnip {

std::vector<OcrTile> plan_ocr_tiles(Point image, int engine_limit) {
    constexpr int border = 12;
    if (image.x <= 0 || image.y <= 0 || engine_limit < 256 + 2 * border) return {};
    const int limit = std::min(engine_limit, 4096) - 2 * border;
    // Keep entire rows together. Only the long axis needs overlapping tiles.
    const bool vertical = image.x <= limit || image.x <= 3LL * image.y;
    const int across = vertical ? image.x : image.y;
    const int along = vertical ? image.y : image.x;
    const double enlarged = std::max(image.x, image.y) <= 1100 && std::min(image.x, image.y) < 320 ? 2.0 : 1.0;
    const double scale = std::min(enlarged, static_cast<double>(limit) / across);
    const int overlap = std::max(16, static_cast<int>(std::ceil(64 / scale)));
    const int tile_span = static_cast<int>(std::min(static_cast<double>(along), std::floor(limit / scale)));
    const int owned_span = std::max(1, tile_span - 2 * overlap);
    const auto make_rect = [&](int from, int to) {
        return vertical ? Rect{0, from, image.x, to} : Rect{from, 0, to, image.y};
    };
    const auto raster = [&](Rect sample) {
        return Point{std::clamp(static_cast<int>(std::lround(sample.width() * scale)), 1, limit),
                     std::clamp(static_cast<int>(std::lround(sample.height() * scale)), 1, limit)};
    };
    if (along <= std::floor(limit / scale)) {
        const auto full = make_rect(0, along);
        return {{full, full, raster(full), border}};
    }
    if ((static_cast<int64_t>(along) + owned_span - 1) / owned_span > 96) return {};
    std::vector<OcrTile> tiles;
    for (int offset = 0; offset < along;) {
        const auto end = offset + std::min(owned_span, along - offset);
        const auto sample = make_rect(std::max(0, offset - overlap), end + std::min(overlap, along - end));
        tiles.push_back({sample, make_rect(offset, end), raster(sample), border});
        offset = end;
    }
    return tiles;
}

Rect ocr_preview_region(Point image, Point viewport, Point center) {
    if (image.x <= 0 || image.y <= 0 || viewport.x <= 0 || viewport.y <= 0) return {};
    const auto visible = [](int length, int cross, int view_length, int view_cross) {
        const auto fitted_cross = std::min<int64_t>(view_cross, 2LL * cross);
        return static_cast<int>(std::clamp(view_length * static_cast<int64_t>(cross) / fitted_cross, int64_t{1}, int64_t{length}));
    };
    if (image.y >= 3LL * image.x) {
        const int height = visible(image.y, image.x, viewport.y, viewport.x);
        const int top = std::clamp(center.y - height / 2, 0, image.y - height);
        return {0, top, image.x, top + height};
    }
    if (image.x >= 3LL * image.y) {
        const int width = visible(image.x, image.y, viewport.x, viewport.y);
        const int left = std::clamp(center.x - width / 2, 0, image.x - width);
        return {left, 0, left + width, image.y};
    }
    return {0, 0, image.x, image.y};
}

Rect ocr_word_bounds(const OcrTile& tile, float x, float y, float width, float height) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
        return {};
    const auto at = [&](double value, int span, int raster) {
        return std::clamp(value - tile.border, 0.0, static_cast<double>(raster)) * span / raster;
    };
    const auto fx = [&](double v) { return at(v, tile.sample.width(), tile.raster.x); };
    const auto fy = [&](double v) { return at(v, tile.sample.height(), tile.raster.y); };
    return {tile.sample.left + static_cast<int>(std::floor(fx(x))), tile.sample.top + static_cast<int>(std::floor(fy(y))),
            tile.sample.left + static_cast<int>(std::ceil(fx(static_cast<double>(x) + width))),
            tile.sample.top + static_cast<int>(std::ceil(fy(static_cast<double>(y) + height)))};
}

bool ocr_paragraph_continues(Rect previous, Rect next) {
    if (previous.empty() || next.empty()) return false;
    const int height = std::max(previous.height(), next.height());
    const int gap = next.top - previous.bottom;
    const int overlap = std::min(previous.right, next.right) - std::max(previous.left, next.left);
    return gap >= -1 && gap <= height * 3 / 4 && std::abs(previous.left - next.left) <= std::max(5, height / 2) &&
        std::min(previous.height(), next.height()) * 3 >= height * 2 &&
        overlap >= std::min(previous.width(), next.width()) * 3 / 4;
}

std::wstring_view ocr_soft_line_separator(wchar_t previous, wchar_t next) {
    const auto cjk = [](wchar_t ch) { return ch >= 0x2e80 && ch <= 0x9fff; };
    return cjk(previous) && cjk(next) ? L"" : L" ";
}

std::wstring join_ocr_lines(std::span<const OcrLine> lines, OcrTextFlow flow, std::vector<size_t>* line_offsets) {
    std::wstring text;
    Rect previous;
    if (line_offsets) {
        line_offsets->clear();
        line_offsets->reserve(lines.size());
    }
    for (const auto& line : lines) {
        if (!line.text.empty() && !text.empty()) {
            if (flow == OcrTextFlow::Lines) text += L"\r\n";
            else if (ocr_paragraph_continues(previous, line.bounds)) text += ocr_soft_line_separator(text.back(), line.text.front());
            else text += L"\r\n\r\n";
        }
        if (line_offsets) line_offsets->push_back(text.size());
        if (line.text.empty()) continue;
        text += line.text;
        previous = line.bounds;
    }
    return text;
}

bool review_ocr(OcrPresentation presentation, Point image, Point monitor, bool alternate) {
    bool review = presentation == OcrPresentation::Review;
    if (presentation == OcrPresentation::Automatic) {
        const auto area = static_cast<int64_t>(image.x) * image.y;
        const auto screen = static_cast<int64_t>(monitor.x) * monitor.y;
        review = image.y >= 3LL * image.x || image.x > monitor.x || image.y > monitor.y || area >= (screen + 5) / 6;
    }
    return review != alternate;
}

} // namespace wsnip
