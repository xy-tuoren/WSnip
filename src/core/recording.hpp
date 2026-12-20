#pragma once

#include "core/image.hpp"

#include <optional>

namespace wsnip {

Rect recording_panel_bounds(Rect region, Rect work, Point panel_size, int gap);
Rect adjust_recording_region(Rect start, Handle grip, Point delta, Rect monitor, int minimum);

enum class RecordingFormat { Mp4, Gif };
enum class RecordingQuality { Standard, High, Original };
enum class RecordingAudio { None, System, Microphone, Both };

struct RecordingOptions {
    RecordingFormat format{RecordingFormat::Mp4};
    RecordingQuality quality{RecordingQuality::High};
    int frames_per_second{30}; // Zero uses the display's nominal refresh rate.
    RecordingAudio audio{RecordingAudio::None};
    bool show_cursor{true};
    bool separate_audio_tracks{};
};

inline constexpr int64_t media_second = 10'000'000;
inline constexpr int audio_rate = 48'000;
inline constexpr int audio_channels = 2;

Point recording_size(Point source, RecordingOptions options);
int recording_rate(RecordingOptions options, int display_rate);
uint32_t recording_bitrate(Point size, int fps, RecordingQuality quality);
Point recording_pixel_extent(Point source, Point output);
Image scale_recording_frame(const Image& source, Point size);
// Borrowed pixels from a top-down screen DIB or a mapped BGRA8 texture.
struct RecordingRows {
    std::span<const uint32_t> pixels;
    Point size;
    size_t stride{}; // In pixels, zero for tightly packed rows.
};

// Ignore the unused fourth byte. Return nullopt for an exact repeat of the
// uncomposited output, or an empty image on bad input.
std::optional<Image> recording_from_bgrx(RecordingRows rows, Point size, const Image* previous = nullptr);
size_t nv12_bytes(Point size);
bool encode_nv12(const Image& source, std::span<uint8_t> destination);

// All timestamps use the same monotonic clock, in 100-nanosecond units.
class RecordingClock {
public:
    void resume(int64_t at);
    void pause(int64_t at);
    int64_t at(int64_t timestamp) const;
    int64_t segment_start() const { return segment_; }
private:
    int64_t segment_{};
    int64_t elapsed_{};
    bool running_{};
};

} // namespace wsnip
