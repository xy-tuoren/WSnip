#include "core/image_text.hpp"

#include <climits>
#include <utility>

namespace wsnip {

void ImageText::load(const std::vector<OcrLine>& lines) {
    words_.clear();
    transcript_.clear();
    clear();
    for (const auto& line : lines) {
        if (line.bounds.empty() || line.text.empty()) continue;
        if (!transcript_.empty()) transcript_ += L"\r\n";
        const auto line_begin = transcript_.size();
        const auto first = words_.size();
        size_t offset = 0;
        for (const auto& word : line.words) {
            if (word.bounds.empty() || word.text.empty()) continue;
            const auto begin = line.text.find(word.text, offset);
            if (begin == std::wstring::npos) {
                words_.resize(first);
                break;
            }
            offset = begin + word.text.size();
            words_.push_back({word.bounds, line_begin + begin, line_begin + offset});
        }
        const auto line_end = line_begin + line.text.size();
        // Keep punctuation and spacing from the OCR line. A line with no reliable
        // word offsets stays selectable as a unit.
        if (words_.size() == first) words_.push_back({line.bounds, line_begin, line_end});
        else {
            words_[first].begin = line_begin;
            words_.back().end = line_end;
        }
        transcript_ += line.text;
    }
}

std::optional<size_t> ImageText::hit(Point pixel, bool nearest) const {
    std::optional<size_t> index;
    std::pair<int, int> best{INT_MAX, INT_MAX};
    for (size_t i = 0; i < words_.size(); ++i) {
        const auto bounds = words_[i].bounds;
        if (bounds.contains(pixel)) return i;
        if (!nearest) continue;
        const auto dx = std::max({0, bounds.left - pixel.x, pixel.x - (bounds.right - 1)});
        const auto dy = std::max({0, bounds.top - pixel.y, pixel.y - (bounds.bottom - 1)});
        const std::pair distance{dy, dx};
        if (distance < best) {
            best = distance;
            index = i;
        }
    }
    return index;
}

bool ImageText::select(size_t anchor, size_t caret) {
    if (anchor >= words_.size() || caret >= words_.size() || (anchor_ == anchor && caret_ == caret)) return false;
    anchor_ = anchor;
    caret_ = caret;
    return true;
}

bool ImageText::clear() {
    if (!anchor_) return false;
    anchor_.reset();
    caret_.reset();
    return true;
}

std::span<const ImageText::Word> ImageText::selected() const {
    if (!anchor_) return {};
    const auto [first, last] = std::minmax(*anchor_, *caret_);
    return std::span(words_).subspan(first, last - first + 1);
}

std::wstring_view ImageText::text() const {
    const auto selection = selected();
    if (selection.empty()) return {};
    const auto begin = selection.front().begin;
    return std::wstring_view(transcript_).substr(begin, selection.back().end - begin);
}

Point image_text_pixel(Point cursor, Rect placement, Point image_size) {
    if (placement.empty() || image_size.x <= 0 || image_size.y <= 0) return {};
    const auto x = std::clamp(cursor.x, placement.left, placement.right - 1) - placement.left;
    const auto y = std::clamp(cursor.y, placement.top, placement.bottom - 1) - placement.top;
    return {static_cast<int>(int64_t{x} * image_size.x / placement.width()),
            static_cast<int>(int64_t{y} * image_size.y / placement.height())};
}

Rect image_text_placement(Rect pixels, Point image_size, Rect placement) {
    if (placement.empty() || image_size.x <= 0 || image_size.y <= 0) return {};
    pixels = intersect(pixels, {0, 0, image_size.x, image_size.y});
    if (pixels.empty()) return {};
    const auto x = [&](int pixel, int rounding) {
        return placement.left + static_cast<int>((int64_t{pixel} * placement.width() + rounding) / image_size.x);
    };
    const auto y = [&](int pixel, int rounding) {
        return placement.top + static_cast<int>((int64_t{pixel} * placement.height() + rounding) / image_size.y);
    };
    return {x(pixels.left, 0), y(pixels.top, 0), x(pixels.right, image_size.x - 1), y(pixels.bottom, image_size.y - 1)};
}

} // namespace wsnip
