#include "core/audio_timeline.hpp"

#include <cmath>
#include <limits>

namespace wsnip {

int64_t audio_frame_at(int64_t media_time) {
    const auto fraction = media_time % media_second * audio_rate;
    const auto rounding = fraction >= 0 ? media_second / 2 : -media_second / 2;
    return media_time / media_second * audio_rate + (fraction + rounding) / media_second;
}

int64_t audio_media_time(int64_t audio_frame) {
    return audio_frame / audio_rate * media_second + audio_frame % audio_rate * media_second / audio_rate;
}

void MicrophonePackets::start(int64_t now) {
    last_packet_ = stable_since_ = retry_after_ = now;
    attempts_ = 0;
    stalled_ = false;
}

bool MicrophonePackets::observe(int64_t now, bool delivered) {
    constexpr auto gap = media_second * 3 / 10;
    if (delivered) {
        if (stalled_ || now - last_packet_ >= gap) stable_since_ = now;
        last_packet_ = now;
        stalled_ = false;
        if (now - stable_since_ >= 2 * media_second) attempts_ = 0;
        return false;
    }
    if (now - last_packet_ < gap) return false;
    stalled_ = true;
    if (attempts_ >= 2 || now < retry_after_) return false;
    ++attempts_;
    retry_after_ = now + media_second * 7 / 10;
    return true;
}

AudioTimeline::AudioTimeline() : samples_(capacity * audio_channels) {}

void AudioTimeline::set_output_scale(float scale) {
    output_scale_ = std::clamp(scale, 0.1f, 1.0f);
}

void AudioTimeline::mix(int64_t start_frame, std::span<const int16_t> samples) {
    const auto first = std::max(start_frame, cursor_);
    const auto end = std::min(start_frame + static_cast<int64_t>(samples.size() / audio_channels), cursor_ + capacity);
    for (auto frame = first; frame < end; ++frame) {
        const auto source = static_cast<size_t>(frame - start_frame) * audio_channels;
        const auto slot = static_cast<size_t>(frame % capacity) * audio_channels;
        for (int channel = 0; channel < audio_channels; ++channel) samples_[slot + channel] += samples[source + channel];
    }
}

size_t AudioTimeline::read(int64_t end_frame, std::span<int16_t> output) {
    const auto end = std::min(end_frame, cursor_ + static_cast<int64_t>(output.size() / audio_channels));
    size_t copied = 0;
    const bool scaled = output_scale_ < 0.999f;
    while (cursor_ < end) {
        const auto slot = static_cast<size_t>(cursor_ % capacity) * audio_channels;
        for (int channel = 0; channel < audio_channels; ++channel) {
            auto& sample = samples_[slot + channel];
            const int32_t value = scaled ? static_cast<int32_t>(std::lround(static_cast<float>(sample) * output_scale_)) : sample;
            output[copied++] = static_cast<int16_t>(std::clamp<int32_t>(value, std::numeric_limits<int16_t>::min(),
                                                                         std::numeric_limits<int16_t>::max()));
            sample = 0;
        }
        ++cursor_;
    }
    return copied;
}

void AudioTimeline::clear_pending() { std::fill(samples_.begin(), samples_.end(), 0); }

} // namespace wsnip
