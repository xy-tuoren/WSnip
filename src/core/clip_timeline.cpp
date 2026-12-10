#include "core/clip_timeline.hpp"

namespace wsnip {

ClipTimeline::ClipTimeline(int64_t source_duration) : source_duration_(std::max<int64_t>(0, source_duration)) {
    if (source_duration_) clips_.push_back({0, source_duration_});
}

int64_t ClipTimeline::duration() const {
    int64_t total = 0;
    for (const auto& clip : clips_) total += clip.duration();
    return total;
}

ClipRange ClipTimeline::edited_range(size_t index) const {
    if (index >= clips_.size()) return {};
    int64_t start = 0;
    for (size_t i = 0; i < index; ++i) start += clips_[i].duration();
    return {start, start + clips_[index].duration()};
}

ClipPosition ClipTimeline::position(int64_t edited_time) const {
    auto remaining = std::max<int64_t>(0, edited_time);
    for (size_t i = 0; i < clips_.size(); ++i) {
        const auto& clip = clips_[i];
        if (remaining < clip.duration() || i + 1 == clips_.size())
            return {i, clip.start + std::min(remaining, clip.duration() - 1)};
        remaining -= clip.duration();
    }
    return {};
}

int64_t ClipTimeline::step(int64_t edited_time, bool forward, bool one_second, ClipSpeed speed,
                           std::span<const int64_t> gif_frame_times) const {
    const auto length = duration();
    const auto at = std::clamp(edited_time, int64_t{0}, length);
    auto delta = clip_source_time(one_second ? media_second : media_second / 10, speed);
    // The GIF index includes a final end timestamp. Like MSnip, use the
    // displayed frame's delay in either direction, independent of playback speed.
    if (!one_second && gif_frame_times.size() > 2) {
        const auto next = std::upper_bound(gif_frame_times.begin(), gif_frame_times.end(), position(at).source);
        if (next != gif_frame_times.begin() && next != gif_frame_times.end())
            delta = std::max<int64_t>(media_second / 20, *next - *(next - 1));
    }
    return forward ? at + std::min(delta, length - at) : at - std::min(delta, at);
}

bool ClipTimeline::can_split(int64_t edited_time) const {
    if (clips_.empty() || clips_.size() >= max_segments) return false;
    const auto at = position(edited_time);
    const auto& clip = clips_[at.index];
    return at.source - clip.start >= split_minimum && clip.end - at.source >= split_minimum;
}

bool ClipTimeline::split(int64_t edited_time) {
    if (!can_split(edited_time)) return false;
    const auto at = position(edited_time);
    clips_.insert(clips_.begin() + at.index + 1, {at.source, clips_[at.index].end});
    clips_[at.index].end = at.source;
    return true;
}

bool ClipTimeline::erase(size_t index) {
    if (clips_.size() <= 1 || index >= clips_.size()) return false;
    clips_.erase(clips_.begin() + index);
    return true;
}

bool ClipTimeline::trim(size_t index, bool start, int64_t source_time) {
    if (index >= clips_.size()) return false;
    auto& clip = clips_[index];
    const auto minimum = std::min(trim_minimum, source_duration_);
    if (start) {
        const auto neighbor = index > 0 ? clips_[index - 1].end : 0;
        const auto next = std::clamp(source_time, neighbor, clip.end - minimum);
        if (next == clip.start) return false;
        clip.start = next;
    } else {
        const auto neighbor = index + 1 < clips_.size() ? clips_[index + 1].start : source_duration_;
        const auto next = std::clamp(source_time, clip.start + minimum, neighbor);
        if (next == clip.end) return false;
        clip.end = next;
    }
    return true;
}

} // namespace wsnip
