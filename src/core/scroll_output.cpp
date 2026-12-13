#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <new>
#include <utility>

namespace wsnip {
Image transpose(const Image& pixels) {
    Image result(pixels.height(), pixels.width());
    if (result.empty()) return result;
    constexpr int tile = 32;
    for (int top = 0; top < pixels.height(); top += tile) {
        for (int left = 0; left < pixels.width(); left += tile) {
            for (int x = left; x < std::min(pixels.width(), left + tile); ++x) {
                auto target = result.row(x);
                for (int y = top; y < std::min(pixels.height(), top + tile); ++y) target[y] = pixels.row(y)[x];
            }
        }
    }
    return result;
}

const uint32_t* ScrollStitcher::body_row(int y) const {
    const auto next = strips_.upper_bound(y);
    if (next == strips_.begin()) return nullptr;
    const auto& [first, strip] = *std::prev(next);
    return y - first < strip.height() ? strip.row(y - first) : nullptr;
}

const uint32_t* ScrollStitcher::output_row(int y) const {
    if (const int length = fragment_length(); length && y >= fragment_begin()) {
        const int local = y - fragment_begin();
        if (local < length) {
            const int row = fragment_->above ? local : local - 2;
            if (row < 0 || row >= length - 2) return fragment_->separator.row(0);
            return fragment_row(row + std::min(0, fragment_->tip));
        }
        y -= length;
    }
    if (y < reached_start_.extra.height()) return reached_start_.extra.row(y);
    y -= reached_start_.extra.height();
    if (y >= content_length()) return reached_end_.extra.row(y - content_length());
    if (y < fixed_.top) return header_.row(y);
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    if (y >= body_end) return footer_.row(y - body_end);
    return body_row(y + span_.first);
}

std::array<scroll_detail::ScrollPanels::Row, 2> ScrollStitcher::output_panels(int y) const {
    if (const int length = fragment_length(); length && y >= fragment_begin()) {
        if (y < fragment_begin() + length) return {};
        y -= length;
    }
    y -= reached_start_.extra.height();
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    return y >= fixed_.top && y < body_end ? panels_.rows(y + span_.first, fixed_.top + span_.first)
                                           : std::array<scroll_detail::ScrollPanels::Row, 2>{};
}

Point ScrollStitcher::output_size() const {
    const int length = output_length();
    return axis_ == ScrollAxis::Vertical ? Point{width_, length} : Point{length, width_};
}

Rect ScrollStitcher::viewport_in_output() const {
    int offset = position_ - span_.first + reached_start_.extra.height();
    if (const int extra = fragment_length()) {
        if (fragment_->active) offset = fragment_->above ? 0 : output_length() - height_;
        else if (fragment_->above) offset += extra;
    }
    return {0, offset, width_, offset + height_};
}

ScrollPreview ScrollStitcher::preview(int cross_pixels, int along_pixels) const {
    ScrollPreview result;
    result.output_size = output_size();
    result.last_extension = last_extension_;
    result.has_gap = fragment_length() != 0;
    if (!previous_ || cross_pixels <= 0 || along_pixels <= 0) return result;
    const auto length = output_length();
    const int cross = std::min(width_, cross_pixels);
    const double scale = static_cast<double>(cross) / width_;
    const int rows = std::min(length, std::max(1, static_cast<int>(along_pixels / scale)));
    const Rect view = viewport_in_output();
    const int start = std::clamp(view.top + height_ / 2 - rows / 2, 0, length - rows);
    result.shows_extended_edge = last_extension_ == ScrollEdge::Start ? start == 0 : start + rows == length;
    const int along = std::max(1, std::min(along_pixels, static_cast<int>(std::lround(rows * scale))));
    Image sampled(cross, along);
    for (int y = 0; y < along; ++y) {
        const int source_y = start + static_cast<int>(static_cast<int64_t>(y) * rows / along);
        const auto* read = output_row(source_y);
        if (!read) continue;
        auto* write = sampled.row(y);
        const auto sample_x = [&](int x) { return static_cast<int>(static_cast<int64_t>(x) * width_ / cross); };
        for (int x = 0; x < cross; ++x) write[x] = read[sample_x(x)];
        for (const auto& panel : output_panels(source_y)) {
            if (panel.pixels.empty()) continue;
            const auto left = (static_cast<int64_t>(panel.x) * cross + width_ - 1) / width_;
            const auto right = (static_cast<int64_t>(panel.x + panel.pixels.size()) * cross + width_ - 1) / width_;
            for (int x = static_cast<int>(left); x < right; ++x) write[x] = panel.pixels[sample_x(x) - panel.x];
        }
    }
    const int top = std::clamp(static_cast<int>(std::lround((view.top - start) * scale)), 0, along - 1);
    const int bottom = std::clamp(static_cast<int>(std::lround((view.bottom - start) * scale)), top + 1, along);
    if (axis_ == ScrollAxis::Vertical) {
        result.image = std::move(sampled);
        result.viewport = {0, top, cross, bottom};
    } else {
        result.image = transpose(sampled);
        result.viewport = {top, 0, bottom, cross};
    }
    return result;
}

template<class Copied>
Image ScrollStitcher::render(Copied copied, ScrollOutputBuffer* buffer) const {
    const int length = output_length();
    const int batch = buffer ? std::max(0, buffer->begin(output_size(), axis_)) : 0;
    if (axis_ == ScrollAxis::Vertical) {
        std::vector<uint32_t> pixels;
        if (!batch) pixels.reserve(static_cast<size_t>(width_) * length);
        for (int start = 0; start < length;) {
            const int end = batch ? start + std::min(length - start, batch) : length;
            auto* data = batch ? buffer->prepare(start, end) : nullptr;
            if (batch && !data) throw std::bad_alloc();
            for (int y = start; y < end; ++y) {
                const auto offset = static_cast<size_t>(y) * width_;
                const auto* row = output_row(y);
                if (batch) {
                    if (row) std::copy_n(row, width_, data + offset);
                    else std::fill_n(data + offset, width_, 0xff000000u);
                } else {
                    if (row) pixels.insert(pixels.end(), row, row + width_);
                    else pixels.insert(pixels.end(), width_, 0xff000000u);
                }
                auto* line = (batch ? data : pixels.data()) + offset;
                for (const auto& panel : output_panels(y))
                    if (!panel.pixels.empty()) std::copy(panel.pixels.begin(), panel.pixels.end(), line + panel.x);
                if (row) copied(row);
            }
            start = end;
        }
        return batch ? buffer->finish() : Image::from_pixels(width_, length, std::move(pixels));
    }

    // Transpose whole tiles into contiguous output columns. Commit only
    // columns reached by the current batch before releasing their strips.
    Image result;
    if (!batch) result = Image(length, width_);
    constexpr int tile = 32;
    std::array<const uint32_t*, tile> rows{};
    for (int start = 0; start < length;) {
        const int end = batch ? start + std::min(length - start, batch) : length;
        auto* data = batch ? buffer->prepare(start, end) : result.row(0);
        if (!data) throw std::bad_alloc();
        for (int y = start; y < end; y += tile) {
            const int count = std::min(end - y, tile);
            for (int i = 0; i < count; ++i) rows[i] = output_row(y + i);
            for (int x = 0; x < width_; ++x) {
                auto* destination = data + static_cast<size_t>(x) * length + y;
                for (int i = 0; i < count; ++i) destination[i] = rows[i] ? rows[i][x] : 0xff000000u;
            }
            for (int i = 0; i < count; ++i) {
                for (const auto& panel : output_panels(y + i))
                    for (size_t x = 0; x < panel.pixels.size(); ++x)
                        data[(panel.x + x) * length + y + i] = panel.pixels[x];
                if (rows[i]) copied(rows[i]);
            }
        }
        start = end;
    }
    return batch ? buffer->finish() : std::move(result);
}

Image ScrollStitcher::finish() const {
    if (!previous_) return {};
    return render([](const uint32_t*) {}, nullptr);
}

Image ScrollStitcher::take_output(ScrollOutputBuffer* buffer) {
    if (!previous_) return {};
    auto page = std::exchange(*this, ScrollStitcher(axis_, max_length_, max_pixels_));
    // A single untouched viewport is already in output order.
    if (page.axis_ == ScrollAxis::Vertical && !page.has_scrolled_ && page.strips_.size() == 1 &&
        page.strips_.begin()->second.height() == page.output_length())
        return std::move(page.strips_.begin()->second);

    // Nothing below needs to track movement or undo another gesture.
    // Drop full-size reference frames before allocating the output.
    page.previous_.reset();
    page.context_.reset();
    page.undo_context_.reset();
    page.sticky_context_.reset();
    page.lost_.reset();
    page.idle_capture_.reset();
    page.edge_push_.reset();
    page.undo_.clear();
    page.panels_.clear_candidates();
    if (!page.fragment_length()) page.fragment_.reset();

    // Each strip is visited in page order, including a detached fragment
    // above or below the main document. Only release it after the final
    // row and its restored side panels have been copied.
    return page.render([&](const uint32_t* row) {
        const auto retire = [row](auto& strips) {
            if (strips.empty()) return false;
            const auto& strip = strips.begin()->second;
            if (row != strip.row(strip.height() - 1)) return false;
            strips.erase(strips.begin());
            return true;
        };
        if (retire(page.strips_) || !page.fragment_ || retire(page.fragment_->strips)) return;
        auto& first = page.fragment_->first.image;
        if (!first.empty() && row == first.row(first.height() - page.fixed_.bottom - 1)) first = {};
    }, buffer);
}

} // namespace wsnip
