#pragma once

#include "core/recording.hpp"

#include <limits>
#include <span>

namespace wsnip {

enum class ClipSpeed { Half, Normal, OneAndHalf, Double };

struct ClipRate {
    int numerator;
    int denominator;
};

constexpr ClipRate clip_rate(ClipSpeed speed) {
    switch (speed) {
    case ClipSpeed::Half: return {1, 2};
    case ClipSpeed::OneAndHalf: return {3, 2};
    case ClipSpeed::Double: return {2, 1};
    default: return {1, 1};
    }
}

// Scale cumulative positions so that every retained segment shares the
// same rounded boundary with the segment that follows it.
constexpr int64_t scale_clip_time(int64_t time, int multiply, int divide) {
    if (time <= 0) return 0;
    const auto fraction = (time % divide * multiply + divide / 2) / divide;
    const auto maximum = std::numeric_limits<int64_t>::max();
    return time / divide > (maximum - fraction) / multiply ? maximum : time / divide * multiply + fraction;
}

constexpr int64_t clip_output_time(int64_t source_time, ClipSpeed speed) {
    const auto [n, d] = clip_rate(speed);
    return scale_clip_time(source_time, d, n);
}

constexpr int64_t clip_source_time(int64_t output_time, ClipSpeed speed) {
    const auto [n, d] = clip_rate(speed);
    return scale_clip_time(output_time, n, d);
}

// Half-open source range. Both source and edited times use Media Foundation
// units of 100 ns, which avoids rounding a cut separately for video and audio.
struct ClipRange {
    int64_t start{};
    int64_t end{};
    int64_t duration() const { return end - start; }
    bool operator==(const ClipRange&) const = default;
};

struct ClipPosition {
    size_t index{};
    int64_t source{};
};

class ClipTimeline {
public:
    static constexpr size_t max_segments = 128;

    explicit ClipTimeline(int64_t source_duration = 0);
    int64_t duration() const;
    int64_t source_duration() const { return source_duration_; }
    const std::vector<ClipRange>& ranges() const { return clips_; }
    ClipRange edited_range(size_t index) const;
    ClipPosition position(int64_t edited_time) const;
    int64_t step(int64_t edited_time, bool forward, bool one_second, ClipSpeed speed,
                 std::span<const int64_t> gif_frame_times = {}) const;
    bool can_split(int64_t edited_time) const;
    bool split(int64_t edited_time);
    bool erase(size_t index);
    bool trim(size_t index, bool start, int64_t source_time);
    bool operator==(const ClipTimeline&) const = default;

private:
    static constexpr auto split_minimum = media_second * 12 / 100;
    static constexpr auto trim_minimum = media_second / 50;
    int64_t source_duration_{};
    std::vector<ClipRange> clips_;
};

} // namespace wsnip
