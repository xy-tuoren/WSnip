#pragma once

#include "core/clip_timeline.hpp"

#include <deque>

namespace wsnip {

// Streaming waveform-similarity overlap-add for stereo PCM. Both the input
// position and output length are in sample frames at the recording rate.
class ClipAudioTempo {
public:
    ClipAudioTempo(ClipSpeed speed, int64_t input_length, int64_t output_length);
    void append(int64_t first, std::span<const int16_t> stereo);
    void finish_input() { available_ = input_length_; }
    int64_t position() const { return output_position_; }
    std::span<const int16_t> next();

private:
    static constexpr int max_hop = audio_rate / 100;
    static constexpr int max_window = 3 * max_hop;

    struct Block {
        int64_t first;
        std::vector<int16_t> stereo;
        int64_t end() const { return first + static_cast<int64_t>(stereo.size() / audio_channels); }
    };

    int frames_needed() const;
    int64_t latest_start() const;
    int64_t expected() const;
    int best_match(int first, int last, int preferred) const;

    ClipSpeed speed_;
    int64_t input_length_;
    int64_t output_length_;
    int hop_;
    int64_t available_{};
    int64_t output_position_{};
    std::deque<Block> blocks_;
    std::array<int16_t, max_window * audio_channels> window_{};
    std::array<int16_t, max_hop * audio_channels> tail_{};
    std::array<int16_t, max_hop * audio_channels> output_{};
};

} // namespace wsnip
