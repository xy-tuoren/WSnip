#pragma once

#include "core/recording.hpp"

namespace wsnip {

int64_t audio_frame_at(int64_t media_time);
int64_t audio_media_time(int64_t audio_frame);

// Accumulates time-aligned stereo PCM from at most two capture endpoints.
// The window advances on read. Unreceived samples play as silence.
class AudioTimeline {
public:
    AudioTimeline();
    void mix(int64_t start_frame, std::span<const int16_t> samples);
    size_t read(int64_t end_frame, std::span<int16_t> output);
    void clear_pending();
    int64_t cursor() const { return cursor_; }

private:
    static constexpr int64_t capacity = 2 * audio_rate;
    std::vector<int32_t> samples_;
    int64_t cursor_{};
};

} // namespace wsnip
