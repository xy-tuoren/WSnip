#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <new>
#include <utility>

namespace wsnip {
Image transpose(const Image& pixels) {
    if (pixels.empty()) return {};
    // The source already satisfies the image budget. Each destination
    // pixel is written once, so a separate full-size fill is unnecessary.
    const auto count = pixels.pixels().size();
    Image::Buffer output{new uint32_t[count]};
    constexpr int tile = 32;
    for (int top = 0; top < pixels.height(); top += tile) {
        for (int left = 0; left < pixels.width(); left += tile) {
            for (int x = left; x < std::min(pixels.width(), left + tile); ++x) {
                auto* target = output.get() + static_cast<size_t>(x) * pixels.height();
                for (int y = top; y < std::min(pixels.height(), top + tile); ++y) target[y] = pixels.row(y)[x];
            }
        }
    }
    return Image::from_buffer(pixels.height(), pixels.width(), count, std::move(output));
}

const uint32_t* ScrollStitcher::body_row(int y) const {
    const auto next = strips_.upper_bound(y);
    if (next == strips_.begin()) return nullptr;
    const auto& [first, strip] = *std::prev(next);
    return y - first < strip.height() ? strip.row(y - first) : nullptr;
}

// Fixed bars and any extra rows at the page ends surround the entire chain.
// Directories and other main-page repairs only apply inside the original body.
int ScrollStitcher::main_row_index(int y) const {
    const int top = reached_start_.extra.height() + fixed_.top;
    if (y < top) return y;
    y -= fragment_->upper.length;
    if (y < top) return -1;
    const int bottom = reached_start_.extra.height() + content_length() - fixed_.bottom;
    if (y < bottom) return y;
    y -= fragment_->lower.length;
    return y < bottom ? -1 : y;
}

ScrollStitcher::FragmentChain::Focus ScrollStitcher::fragment_location(int y) const {
    const int origin = reached_start_.extra.height() + fragment_->upper.length;
    if (y < origin + fixed_.top) return {true, origin + fixed_.top - 1 - y};
    return {false, y - (origin + content_length() - fixed_.bottom)};
}

size_t ScrollStitcher::FragmentSide::locate(int distance) const {
    const auto next = std::upper_bound(parts.begin(), parts.end(), distance,
        [](int d, const Fragment& part) { return d < part.start; });
    return static_cast<size_t>(std::prev(next) - parts.begin());
}

const uint32_t* ScrollStitcher::fragment_row(int y) const {
    const auto [above, distance] = fragment_location(y);
    const auto& side = fragment_->side(above);
    const auto& part = side.parts[side.locate(distance)];
    const int local = distance - part.start;
    if (local < part.link()) {
        if (!part.joined) return fragment_->separator.row(0);
        return part.bridge.row(above ? part.link() - 1 - local : local);
    }
    const int row = local - part.link() + part.trim();
    return part.row(above ? viewport_length() - 1 - row : row);
}

void ScrollStitcher::retire_fragment(int y, const uint32_t* row) {
    const auto [above, distance] = fragment_location(y);
    auto& side = fragment_->side(above);
    auto& part = side.parts[side.locate(distance)];
    if (distance - part.start < part.link()) {
        if (!part.bridge.empty() && row == part.bridge.row(part.bridge.height() - 1)) part.bridge = {};
        return;
    }
    const auto first = part.strips.begin();
    const int skip = above && !first->first ? part.trim() : 0;
    if (row == first->second.row(first->second.height() - skip - 1)) part.strips.erase(first);
}

const uint32_t* ScrollStitcher::output_row(int y) const {
    if (fragment_) {
        const int index = main_row_index(y);
        if (index < 0) return fragment_row(y);
        y = index;
    }
    if (y < reached_start_.extra.height()) return reached_start_.extra.row(y);
    y -= reached_start_.extra.height();
    if (y >= content_length()) return reached_end_.extra.row(y - content_length());
    if (y < fixed_.top) return header_.row(y);
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    if (y >= body_end) return footer_.row(y - body_end);
    return body_row(y + span_.first);
}

scroll_detail::ScrollPanels::Rows ScrollStitcher::output_panels(int y, const uint32_t* source) const {
    if (fragment_) {
        y = main_row_index(y);
        if (y < 0) return {};
    }
    y -= reached_start_.extra.height();
    const int body_end = span_.last - span_.first + height_ - fixed_.bottom;
    if (y < fixed_.top || y >= body_end) return {};
    return panels_.rows(y + span_.first, fixed_.top + span_.first, source);
}

Point ScrollStitcher::output_size() const {
    const int length = output_length();
    return axis_ == ScrollAxis::Vertical ? Point{width_, length} : Point{length, width_};
}

Rect ScrollStitcher::viewport_in_output() const {
    const int leading = fragment_length(true) + reached_start_.extra.height();
    int offset = position_ - span_.first + leading;
    if (fragment_ && fragment_->focus) {
        const auto [above, distance] = *fragment_->focus;
        offset = leading + (above ? -distance : content_length() - height_ + distance);
    }
    return {0, offset, width_, offset + height_};
}

ScrollPreview ScrollStitcher::preview(int cross_pixels, int along_pixels) const {
    ScrollPreview result;
    result.output_size = output_size();
    result.last_extension = last_extension_;
    if (fragment_) {
        for (const auto* side : {&fragment_->upper, &fragment_->lower})
            for (const auto& part : side->parts) if (!part.joined) ++result.gap_count;
    }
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
        for (const auto& panel : output_panels(source_y, read)) {
            if (panel.pixels.empty()) continue;
            const auto left = (static_cast<int64_t>(panel.x) * cross + width_ - 1) / width_;
            const auto right = (static_cast<int64_t>(panel.x + panel.width()) * cross + width_ - 1) / width_;
            for (int x = static_cast<int>(left); x < right; ++x) write[x] = panel[sample_x(x) - panel.x];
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
                for (const auto& panel : output_panels(y, row)) {
                    if (panel.pattern_width) {
                        for (size_t x = 0; x < panel.width(); ++x) line[panel.x + x] = panel[x];
                    } else if (!panel.pixels.empty()) std::copy(panel.pixels.begin(), panel.pixels.end(), line + panel.x);
                }
                if (row) copied(y, row);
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
                for (const auto& panel : output_panels(y + i, rows[i]))
                    for (size_t x = 0; x < panel.width(); ++x)
                        data[(panel.x + x) * length + y + i] = panel[x];
                if (rows[i]) copied(y + i, rows[i]);
            }
        }
        start = end;
    }
    return batch ? buffer->finish() : std::move(result);
}

Image ScrollStitcher::finish() const {
    if (!previous_) return {};
    return render([](int, const uint32_t*) {}, nullptr);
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
    page.removed_view_.reset();
    page.sticky_context_.reset();
    page.sidebar_fling_.reset();
    page.lost_.reset();
    page.idle_capture_.reset();
    page.edge_push_.reset();
    page.undo_.clear();
    page.panels_.clear_candidates();
    if (!page.fragment_length()) page.fragment_.reset();
    else page.fragment_->candidate.reset();

    // Each strip is visited in page order, including a detached fragment
    // above or below the main document. Only release it after the final
    // row and its restored side panels have been copied.
    return page.render([&](int y, const uint32_t* row) {
        if (page.fragment_ && page.main_row_index(y) < 0) {
            page.retire_fragment(y, row);
        } else if (!page.strips_.empty()) {
            const auto& strip = page.strips_.begin()->second;
            if (row == strip.row(strip.height() - 1)) page.strips_.erase(page.strips_.begin());
        }
    }, buffer);
}

} // namespace wsnip
