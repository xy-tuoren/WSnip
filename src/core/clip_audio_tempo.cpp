#include "core/clip_audio_tempo.hpp"

#include <cmath>

namespace wsnip {

ClipAudioTempo::ClipAudioTempo(ClipSpeed speed, int64_t input_length, int64_t output_length)
    : speed_(speed), input_length_(input_length), output_length_(output_length),
      hop_(static_cast<int>(std::clamp<int64_t>(std::min(input_length, output_length) / 2, 1, max_hop))) {}

void ClipAudioTempo::append(int64_t first, std::span<const int16_t> stereo) {
    if (stereo.empty() || output_position_ >= output_length_) return;
    blocks_.push_back({first, {stereo.begin(), stereo.end()}});
    available_ = blocks_.back().end();
}

int ClipAudioTempo::frames_needed() const {
    return static_cast<int>(std::min<int64_t>(2 * hop_, output_length_ - output_position_));
}

int64_t ClipAudioTempo::latest_start() const {
    // Keep both sides of each needed overlap within the source. A partial
    // final grain can start later without fading into zero-padded samples.
    return std::max<int64_t>(0, input_length_ - frames_needed());
}

int64_t ClipAudioTempo::expected() const {
    return std::min(clip_source_time(output_position_, speed_), latest_start());
}

int ClipAudioTempo::best_match(int first, int last, int preferred) const {
    // Use the same offset in both channels so stereo stays in phase. The
    // coarse search is followed by a sample-accurate search around its peak.
    const int overlap = std::min(hop_, frames_needed()) * audio_channels;
    const auto compare = [&](int at, int step, int64_t tail_energy) {
        const auto* data = window_.data() + at * audio_channels;
        int64_t dot = 0, energy = 0;
        for (int i = 0; i < overlap; i += audio_channels * step) {
            for (int ch = 0; ch < audio_channels; ++ch) {
                const auto value = data[i + ch];
                dot += static_cast<int64_t>(tail_[i + ch]) * value;
                energy += static_cast<int64_t>(value) * value;
            }
        }
        if (energy == 0 || tail_energy == 0) return 0.0;
        return static_cast<double>(dot) / std::sqrt(static_cast<double>(tail_energy) * static_cast<double>(energy));
    };
    const auto energy_at = [&](int step) {
        int64_t sum = 0;
        for (int i = 0; i < overlap; i += audio_channels * step) {
            for (int ch = 0; ch < audio_channels; ++ch) {
                const auto value = tail_[i + ch];
                sum += static_cast<int64_t>(value) * value;
            }
        }
        return sum;
    };
    int best = preferred;
    const auto choose = [&](int low, int high, int grid, int step) {
        const auto energy = energy_at(step);
        if (!energy) return;
        double score = compare(best, step, energy);
        for (int at = low; at <= high; at += grid) {
            const auto candidate = compare(at, step, energy);
            if (candidate > score + 1e-8 ||
                (std::abs(candidate - score) <= 1e-8 && std::abs(at - preferred) < std::abs(best - preferred))) {
                score = candidate;
                best = at;
            }
        }
    };
    choose(first, last, 4, 4);
    choose(std::max(first, best - 3), std::min(last, best + 3), 1, 1);
    return best;
}

std::span<const int16_t> ClipAudioTempo::next() {
    if (output_position_ >= output_length_) return {};
    const int search = hop_ / 2;
    const auto center = expected();
    const auto first = std::max<int64_t>(0, center - search);
    const auto last = output_position_ == 0 ? center : std::min(center + search, latest_start());
    const auto required = std::min(input_length_, last + frames_needed());
    if (available_ < required) return {};

    // Missing packets are silent. Copy only the short search window, then
    // release input behind it.
    const auto window_samples = static_cast<size_t>(last - first + frames_needed()) * audio_channels;
    std::fill_n(window_.begin(), window_samples, int16_t{});
    for (const auto& block : blocks_) {
        if (block.first >= required) break;
        const auto begin = std::max(first, block.first);
        const auto end = std::min(required, block.end());
        if (end <= begin) continue;
        std::copy_n(block.stereo.data() + (begin - block.first) * audio_channels,
                    static_cast<size_t>(end - begin) * audio_channels, window_.data() + (begin - first) * audio_channels);
    }
    if (input_length_ == 1 && window_samples > audio_channels) {
        // A single input sample has no next sample to overlap with.
        std::copy_n(window_.data(), audio_channels, window_.data() + audio_channels);
    }

    const auto preferred = static_cast<int>(center - first);
    const auto matched = output_position_ == 0 ? preferred : best_match(0, static_cast<int>(last - first), preferred);
    const auto* block = window_.data() + matched * audio_channels;
    const auto frames = std::min(hop_, frames_needed());
    for (int i = 0; i < frames; ++i) {
        for (int ch = 0; ch < audio_channels; ++ch) {
            const int index = i * audio_channels + ch;
            output_[index] = output_position_ == 0 ? block[index] :
                static_cast<int16_t>((tail_[index] * (hop_ - i) + block[index] * i) / hop_);
        }
    }
    const auto next_overlap = (frames_needed() - frames) * audio_channels;
    std::copy_n(block + frames * audio_channels, next_overlap, tail_.begin());
    output_position_ += frames;
    const auto retain = std::max<int64_t>(0, expected() - search);
    while (!blocks_.empty() && blocks_.front().end() <= retain) blocks_.pop_front();
    return {output_.data(), static_cast<size_t>(frames) * audio_channels};
}

} // namespace wsnip
