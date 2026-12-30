#include "core/gif_writer.hpp"
#include "core/audio_timeline.hpp"
#include "core/clip_audio_tempo.hpp"
#include "core/clip_crop.hpp"
#include "core/clip_timeline.hpp"
#include "core/recording.hpp"
#include "core/recording_overlay.hpp"

#include <filesystem>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace wsnip;

namespace {
void check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

void recording_controls() {
    constexpr Rect work{0, 0, 1920, 1040};
    constexpr Point panel{432, 98};
    check(recording_panel_bounds({200, 100, 800, 500}, work, panel, 9) == Rect{368, 509, 800, 607},
          "An ordinary recording keeps the controls below the region");
    check(recording_panel_bounds({200, 300, 1700, 1020}, work, panel, 9) == Rect{1268, 193, 1700, 291},
          "A recording with too little room below places the controls above");
    check(recording_panel_bounds({0, 0, 1920, 1080}, work, panel, 9) == Rect{1479, 9, 1911, 107},
          "A full monitor capture can place its controls just inside the work area");
    constexpr Rect scaled_work{-1600, -940, 0, 0};
    check(recording_panel_bounds({-1600, -1000, 0, 0}, scaled_work, {648, 147}, 14) == Rect{-662, -926, -14, -779},
          "A full monitor fallback uses scaled pixels and respects a top taskbar on a negative-coordinate display");
    check(recording_panel_bounds({0, 0, 380, 400}, {0, 0, 380, 400}, panel, 9).empty(),
          "A work area narrower than the toolbar cannot fit unscaled controls");
}

void recording_region_edits() {
    constexpr Rect display{-1600, -900, 0, 0}, initial{-1400, -700, -1100, -500};
    constexpr Point delta{17, -13};
    constexpr std::array<Rect, 8> expected{{{-1383,-713,-1100,-500}, {-1400,-713,-1100,-500},
        {-1400,-713,-1083,-500}, {-1400,-700,-1083,-500}, {-1400,-700,-1083,-513},
        {-1400,-700,-1100,-513}, {-1383,-700,-1100,-513}, {-1383,-700,-1100,-500}}};
    for (size_t i = 0; i < handles.size(); ++i)
        check(adjust_recording_region(initial, handles[i], delta, display, 72) == expected[i],
              "All eight recording grips keep their opposite edges fixed");
    check(adjust_recording_region(initial, Handle::None, {-3000,4000}, display, 72) == Rect{-1600,-200,-1300,0} &&
          adjust_recording_region(initial, Handle::NE, {3000,-4000}, display, 72) == Rect{-1400,-900,0,-500},
          "Recording edits stop at the source monitor edges in physical pixels");
    check(adjust_recording_region(initial, Handle::NW, {900,900}, display, 72) == Rect{-1172,-572,-1100,-500} &&
          adjust_recording_region(initial, Handle::SE, {-900,-900}, display, 72) == Rect{-1400,-700,-1328,-628},
          "Crossing the opposite corner preserves the minimum without moving that corner");
    constexpr Rect small{-75,-52,-7,-4};
    check(adjust_recording_region(small, Handle::NW, {9,9}, display, 72) == small &&
          adjust_recording_region(small, Handle::None, {1,0}, display, 72) == small.offset(1,0),
          "An already accepted small recording can move without jumping to a larger size");
}

void clip_timeline() {
    const auto second = media_second;
    ClipTimeline clip(5 * second);
    check(clip.ranges() == std::vector{ClipRange{0, 5 * second}}, "A fresh clip retains the source");
    check(!clip.split(second / 12) && !clip.erase(0), "Splits need two viable pieces and deletion retains at least one");
    check(clip.split(second) && clip.split(3 * second) && !clip.split(3 * second), "Split records unique interior boundaries");
    check(clip.erase(1) && clip.duration() == 3 * second, "Removing a fragment closes the edited gap");
    check(clip.edited_range(1) == ClipRange{second, 3 * second}, "The right clip moves immediately after the left clip");
    check(clip.position(second - 1).source == second - 1 && clip.position(second).source == 3 * second &&
          clip.position(second).index == 1, "The following source clip owns a shared edited boundary");
    check(clip.position(10 * second).source == 5 * second - 1, "The last preview position remains inside the source");
    check(clip.trim(0, false, 4 * second) && clip.ranges()[0].end == 3 * second &&
          !clip.trim(1, true, second), "Trimming into a deleted gap cannot cross another retained clip");
    check(clip.trim(1, true, 4 * second) && clip.duration() == 4 * second, "Trimming a selected clip changes the edited duration");
    ClipTimeline brief(5);
    check(!brief.trim(0, true, 5) && !brief.split(2) && brief.duration() == 5, "Very short captures remain valid");
}

void clip_steps() {
    constexpr int64_t ms = media_second / 1000;
    ClipTimeline clip(4000 * ms);
    check(clip.step(0, true, false, ClipSpeed::Normal) == 100 * ms &&
          clip.step(800 * ms, false, true, ClipSpeed::Half) == 300 * ms &&
          clip.step(3000 * ms, true, true, ClipSpeed::Double) == 4000 * ms,
          "Short and one-second MP4 steps use output speed and clamp to the retained timeline");
    constexpr std::array<int64_t, 6> frames{0, 20 * ms, 200 * ms, 1000 * ms, 2400 * ms, 4000 * ms};
    check(clip.step(0, true, false, ClipSpeed::Double, frames) == 50 * ms &&
          clip.step(200 * ms, true, false, ClipSpeed::Double, frames) == 1000 * ms &&
          clip.step(4000 * ms, false, false, ClipSpeed::Normal, frames) == 2400 * ms,
          "GIF stepping uses the displayed frame delay in either direction with a 50ms minimum");
    check(clip.split(1000 * ms) && clip.split(2400 * ms) && clip.erase(1) &&
          clip.step(1000 * ms, true, false, ClipSpeed::Normal, frames) == 2600 * ms &&
          clip.step(1000 * ms, false, true, ClipSpeed::Half, frames) == 500 * ms,
          "Resolve a cut to the retained source frame before stepping across a removed span");
    constexpr int64_t limit = std::numeric_limits<int64_t>::max();
    check(ClipTimeline(limit).step(limit - 1, true, true, ClipSpeed::Double) == limit &&
          ClipTimeline{}.step(0, false, true, ClipSpeed::Normal) == 0, "Stepping clamps empty and very long timelines safely");
}

void clip_speed() {
    check(clip_output_time(10 * media_second, ClipSpeed::Half) == 20 * media_second &&
          clip_output_time(10 * media_second, ClipSpeed::Double) == 5 * media_second &&
          clip_output_time(9 * media_second, ClipSpeed::OneAndHalf) == 6 * media_second,
          "Playback rates scale the duration by the exact ratio");
    const auto speed = ClipSpeed::OneAndHalf;
    constexpr int64_t segment = 3'333'334;
    const auto first = clip_output_time(segment, speed);
    const auto second = clip_output_time(2 * segment, speed);
    const auto third = clip_output_time(3 * segment, speed);
    check(first == 2'222'223 && second - first == 2'222'222 && third - second == 2'222'223,
          "Cumulative timestamps carry sub-tick rounding across cuts");
    check(clip_source_time(6 * media_second, speed) == 9 * media_second &&
          clip_output_time(std::numeric_limits<int64_t>::max(), ClipSpeed::Half) == std::numeric_limits<int64_t>::max(),
          "Speed maps playback time back to source time without overflow");
}

std::vector<int16_t> change_tempo(const std::vector<int16_t>& input, ClipSpeed speed, size_t packet_size) {
    const auto length = static_cast<int64_t>(input.size() / audio_channels);
    const auto output_length = clip_output_time(length, speed);
    ClipAudioTempo tempo(speed, length, output_length);
    std::vector<int16_t> output;
    const auto drain = [&] {
        for (auto samples = tempo.next(); !samples.empty(); samples = tempo.next())
            output.insert(output.end(), samples.begin(), samples.end());
    };
    for (size_t at = 0; at < input.size(); at += packet_size) {
        tempo.append(static_cast<int64_t>(at / audio_channels),
                     std::span(input).subspan(at, std::min(packet_size, input.size() - at)));
        drain();
    }
    tempo.finish_input();
    drain();
    check(tempo.position() == output_length && output.size() == static_cast<size_t>(output_length) * audio_channels,
          "Tempo PCM must end at its exact output sample boundary");
    return output;
}

void clip_audio_tempo() {
    constexpr int count = audio_rate / 2 + 47;
    constexpr double pitch = 443.0;
    std::vector<int16_t> input(count * audio_channels);
    for (int i = 0; i < count; ++i) {
        input[i * audio_channels] = static_cast<int16_t>(6'000 * std::sin(6.283185307179586 * pitch * i / audio_rate));
        input[i * audio_channels + 1] = static_cast<int16_t>(-input[i * audio_channels]);
    }
    for (const auto speed : {ClipSpeed::Half, ClipSpeed::OneAndHalf, ClipSpeed::Double}) {
        const auto samples = change_tempo(input, speed, 641 * audio_channels);
        check(samples == change_tempo(input, speed, 173 * audio_channels), "Packet boundaries cannot change output PCM");
        // Leave 20 ms at each end for a partial period and overlap adjustment.
        constexpr auto edge = audio_rate / 50;
        const auto frames = samples.size() / audio_channels;
        int cycles = 0;
        for (size_t i = edge; i < frames - edge; ++i) {
            const auto at = i * audio_channels;
            check(samples[at] == -samples[at + 1], "Tempo keeps the two channels in phase");
            if (samples[at] >= 0 && samples[at - audio_channels] < 0) ++cycles;
        }
        const auto frequency = static_cast<double>(cycles) * audio_rate / static_cast<double>(frames - 2 * edge);
        check(std::abs(frequency - pitch) < 12, "Tempo preserves pitch at each editing speed");
    }
    for (const int frames : {1, 95, 483, 6'127}) {
        const std::vector<int16_t> constant(static_cast<size_t>(frames) * audio_channels, 4'000);
        const auto slowed = change_tempo(constant, ClipSpeed::Half, 337 * audio_channels);
        check(std::ranges::all_of(slowed, [](auto value) { return value == 4'000; }),
              "Slowing down must not mix padding into the final overlap or short clips");
    }
}

void clip_crop() {
    const Point size{192, 144};
    const Rect odd{15, 9, 144, 106};
    check(clip_crop_rect(size, odd, false) == odd, "GIF crop keeps odd dimensions");
    check(clip_crop_rect(size, odd, true) == Rect{15, 9, 143, 105}, "MP4 crop aligns extents without moving the origin");
    check(clip_crop_rect(size, {191, 12, 193, 100}, true).empty(), "MP4 rejects a one-pixel crop");
    check(centered_clip_crop(size, {16, 9}, true) == Rect{0, 18, 192, 126}, "16:9 fits the source with even sides");
    const Rect square{30, 20, 110, 100};
    check(resize_clip_crop(size, square, Handle::NW, {-30, -50}, {1, 1}, true) == Rect{10, 0, 110, 100},
          "Aspect-locked corner crop holds the opposite corner at the top boundary");
    check(resize_clip_crop(size, square, Handle::W, {9, 0}, {}, true) == Rect{40, 20, 110, 100},
          "Free MP4 resize from the left only moves the dragged edge");
    check(resize_clip_crop(size, square, Handle::None, {512, -200}, {1, 1}, true) == Rect{112, 0, 192, 80},
          "Moving a crop preserves its size at the source boundary");
    check(draw_clip_crop(size, {80, 85}, {30, 30}, {4, 3}, true) == Rect{32, 49, 80, 85},
          "Reverse drag anchors the selected aspect at the starting corner");
}

void recording_source_pixels() {
    const auto truncated = recording_from_bgrx({{}, {64, 64}}, {32, 32});
    check(truncated && truncated->empty(), "A truncated recording buffer is a read failure, not a repeat");
    const std::array<uint32_t, 6> small{};
    const auto narrow = recording_from_bgrx({small, {3, 2}, 2}, {3, 2});
    const auto overflow = recording_from_bgrx({small, {3, 2}, SIZE_MAX}, {3, 2});
    check(narrow && narrow->empty() && overflow && overflow->empty(),
          "Reject a short or overflowing mapped row pitch");
    check(Image::from_bgrx(3, 2, small, 2).empty() && Image::from_bgrx(3, 2, small, SIZE_MAX).empty() &&
          Image::from_bgrx(0, 1, small).empty() && Image::from_bgrx(-1, 3, small).empty() &&
          Image::from_bgrx(3, 0, small).empty() && Image::from_bgrx(65536, 65536, small).empty() &&
          Image::from_bgrx(1, 1, small, SIZE_MAX).row(0)[0] == 0xff000000u, "Validate BGRX extent before allocation");
    for (const Point size : {Point{1, 16385}, Point{257, 129}, Point{16383, 3}, Point{16384, 3}, Point{16385, 3}}) {
        for (int padding : {0, 13}) {
            const size_t pitch = size.x + padding;
            std::vector<uint32_t> bytes(pitch * (size.y - 1) + size.x);
            uint32_t seed = 187;
            for (auto& pixel : bytes) pixel = seed = seed * 1664525u + 1013904223u;
            const auto original = bytes;
            auto source = Image(size.x + 2, size.y + 2, 0);
            for (int y = 0; y < size.y; ++y)
                std::copy_n(original.data() + pitch * y, size.x, source.row(y + 1) + 1);
            const auto region = source.crop({1, 1, size.x + 1, size.y + 1});
            source = {};
            for (int y = 0; y < size.y; ++y)
                check(std::equal(region.row(y), region.row(y) + size.x, original.data() + pitch * y),
                      "Strided crops own the selected rows and preserve their alpha");
            const auto out = Image::from_bgrx(size.x, size.y, bytes, padding ? pitch : 0);
            check(out.bounds() == Rect{0, 0, size.x, size.y} && bytes == original, "BGRX mapping is read-only");
            bytes.pop_back();
            check(Image::from_bgrx(size.x, size.y, bytes, pitch).empty(), "Reject the last missing BGRX pixel");
            std::fill(bytes.begin(), bytes.end(), 0);
            for (int y = 0; y < size.y; ++y) for (int x = 0; x < size.x; ++x)
                check(out.row(y)[x] == (original[pitch * y + x] | 0xff000000u), "Batch and tail own only visible pixels");
        }
    }
    // Compare the direct DIB path with the old opaque copy, crop and scale.
    for (const Point source : {Point{65, 35}, Point{64, 34}, Point{127, 73}, Point{519, 137}}) {
        Image raw(source.x, source.y);
        uint32_t value = 17;
        for (auto& pixel : raw.pixels()) pixel = value = value * 1664525u + 1013904223u;
        Image opaque = raw;
        opaque.make_opaque();
        const auto stride = static_cast<size_t>(source.x + 13);
        std::vector<uint32_t> padded(stride * (source.y - 1) + source.x, 0x7f8040ffu);
        for (int y = 0; y < source.y; ++y) std::copy_n(raw.row(y), source.x, padded.data() + stride * y);
        const RecordingRows mapped{padded, source, stride};
        for (const Point size : {source, Point{source.x & ~1, source.y & ~1}, Point{43, 23}, Point{1, 1}}) {
            const auto expected = scale_recording_frame(opaque, size);
            const auto first = recording_from_bgrx({raw.pixels(), source}, size);
            const auto texture = recording_from_bgrx(mapped, size);
            check(texture && std::ranges::equal(texture->pixels(), expected.pixels()) &&
                  !recording_from_bgrx(mapped, size, &expected), "Mapped row padding must not enter the output");
            padded[source.x] ^= 1;
            check(!recording_from_bgrx(mapped, size, &expected), "Ignore changes to row padding");
            const RecordingRows short_view{mapped.pixels.first(mapped.pixels.size() - 1), source, stride};
            const auto invalid = recording_from_bgrx(short_view, size);
            check(invalid && invalid->empty(), "Reject a truncated final row before copying or scaling");
            check(first && first->bounds() == expected.bounds() && std::ranges::equal(first->pixels(), expected.pixels()),
                  "Direct recording input must preserve the original opaque crop and resampling");
            const Image wrong_size(size.x + 1, size.y, 0);
            const auto reset = recording_from_bgrx({raw.pixels(), source}, size, &wrong_size);
            check(reset && std::ranges::equal(reset->pixels(), expected.pixels()), "Ignore a different-sized reference");
            const auto same = recording_from_bgrx({raw.pixels(), source}, size, &expected);
            check(!same, "A static source does not produce a duplicate recording frame");
            auto changed = raw;
            for (auto& pixel : changed.pixels()) pixel ^= 0xff000000;
            check(!recording_from_bgrx({changed.pixels(), source}, size, &expected),
                  "An unused DIB byte changing does not repaint the recording");
            if (recording_pixel_extent(source, size) != size) continue;
            if (source != size) {
                changed.pixels().back() ^= 0x00ffffff;
                check(!recording_from_bgrx({changed.pixels(), source}, size, &expected),
                      "NV12 padding outside the output must not advance a static frame");
            }
            changed.row(size.y - 1)[size.x - 1] ^= 1;
            const auto last = recording_from_bgrx({changed.pixels(), source}, size, &expected);
            check(last && last->pixels().back() == (expected.pixels().back() ^ 1),
                  "One bit in the last visible pixel must advance the recording");
        }
    }
}

void timing_and_pixels() {
    RecordingOptions options;
    check(recording_size({2561, 1441}, options) == Point{1920, 1080}, "HD preserves aspect and makes NV12 dimensions even");
    check(recording_size({47, 51}, options) == Point{46, 50}, "odd dimensions crop by one pixel");
    check(recording_size({1, 21}, options) == Point{}, "subpixel chroma regions are rejected");
    options.frames_per_second = 0;
    check(recording_rate(options, 144) == 120 && recording_rate(options, 75) == 75, "display rate is bounded");
    check(recording_rate(options, 144, {3840, 2160}) == 60 && recording_rate(options, 144, {1440, 2560}) == 120 &&
          recording_rate(options, 144, {1440, 2562}) == 60 && recording_rate(options, 50, {3840, 2160}) == 50,
          "The panel and encoder apply the native rate limit to the actual output size");
    options.format = RecordingFormat::Gif;
    check(recording_size({125, 155}, options) == Point{125, 155}, "GIF preserves odd dimensions");
    check(recording_rate(options, 144) == 12, "GIF sampling uses the selected quality budget");
    check(recording_size({2400, 1200}, options) == Point{960, 480}, "The default GIF preset uses a 960 px long side");
    constexpr int widths[]{720, 960, 1280, 720, 1080, 1600};
    constexpr int rates[]{10, 12, 15, 8, 12, 16};
    for (size_t i = 0; i < std::size(widths); ++i) {
        options.gif_preset = static_cast<GifRecordingPreset>(i);
        check(recording_rate(options, 120) == rates[i] &&
              recording_size({3200, 1600}, options) == Point{widths[i], widths[i] / 2} &&
              recording_size({1600, 3200}, options) == Point{widths[i] / 2, widths[i]},
              "Use matching GIF resolution and cadence in either direction, including previous presets");
    }
    check(recording_size({3200, 3200}, options) == Point{1385, 1385}, "Rounding must respect the GIF area limit");
    options.gif_preset = static_cast<GifRecordingPreset>(-1);
    check(recording_rate(options, 120) == 12 && recording_size({2400, 1200}, options) == Point{960, 480},
          "An out-of-range GIF preset cannot index past the table");

    RecordingClock clock;
    clock.resume(50);
    clock.pause(300);
    check(clock.at(800) == 250, "paused time is fixed");
    clock.pause(810);
    clock.resume(1000);
    clock.resume(1100);
    check(clock.at(1200) == 450, "resuming excludes paused time and repeated requests");

    auto canvas = Image(2, 2, 0xff000000);
    canvas.pixels()[1] = 0xffffffff;
    canvas.pixels()[2] = 0xffff0000;
    canvas.pixels()[3] = 0xff00ff00;
    std::array<uint8_t, 6> nv12{};
    check(nv12_bytes({2, 2}) == 6 && nv12_bytes({3, 2}) == 0, "NV12 requires a two-pixel chroma grid");
    check(encode_nv12(canvas, nv12), "BGRA to BT.709 NV12");
    check(nv12 == std::array<uint8_t, 6>{16, 235, 63, 172, 100, 130}, "luma and interleaved chroma order");
    const auto scaled = scale_recording_frame(canvas, {1, 1});
    check(scaled.pixels()[0] == 0xff808040, "four-tap downsample averages the channels separately");
    check(recording_pixel_extent({5, 4}, {4, 4}) == Point{4, 4}, "compositing follows the native pixel crop without stretching");
    const auto cropped = scale_recording_frame(Image(5, 4, 0xffccee00), {4, 4});
    check(cropped.bounds() == Rect{0, 0, 4, 4} && cropped.pixels()[0] == 0xffccee00, "even-side crop retains native pixels");
}

void microphone_delivery() {
    constexpr auto ms = media_second / 1000;
    MicrophonePackets packets;
    packets.start(0);
    check(!packets.stalled() && !packets.observe(290 * ms, false), "Wait through a slow first buffer");
    check(!packets.observe(310 * ms, true) && !packets.stalled(), "A real packet wins over an elapsed deadline");
    for (int t = 320; t <= 2000; t += 40)
        check(!packets.observe(t * ms, true), "Silent packets still count as normal microphone delivery");
    check(!packets.observe(2299 * ms, false) && packets.observe(2300 * ms, false) && packets.stalled(),
          "Restart a microphone that stopped producing packets");
    check(!packets.observe(2301 * ms, false) && !packets.observe(2999 * ms, false) &&
          packets.observe(3000 * ms, false), "Back off before one last recovery attempt");
    for (int t = 3300; t <= 20000; t += 100)
        check(!packets.observe(t * ms, false) && packets.stalled(), "A disconnected device cannot cause a restart loop");
    check(!packets.observe(20010 * ms, true) && !packets.stalled(), "Hide the interruption notice as soon as a packet arrives");
    check(!packets.observe(20400 * ms, false) && packets.stalled(), "An isolated buffer cannot renew the retry budget");
    for (int t = 20500; t <= 22500; t += 100)
        check(!packets.observe(t * ms, true), "Continuous delivery recovers without touching the device");
    check(packets.observe(22800 * ms, false), "A healthy stream gets a new budget for a later interruption");
    packets.start(60000 * ms);
    check(!packets.stalled() && !packets.observe(60001 * ms, false) && packets.observe(60300 * ms, false),
          "Elapsed pause time cannot count as missing microphone data");
}

void audio_timing() {
    check(audio_frame_at(media_second / 10) == 4800 && audio_media_time(4800) == media_second / 10,
          "audio uses the recording clock");
    check(audio_frame_at(-audio_media_time(6)) == -6, "negative audio timestamps can be clipped at session start");
    AudioTimeline timeline;
    const std::array<int16_t, 6> system{1000, 2000, 27000, -28000, 70, 80};
    const std::array<int16_t, 4> mic{15000, -10000, 20, 50};
    timeline.mix(-1, system);
    timeline.mix(0, mic);
    std::array<int16_t, 6> block{};
    check(timeline.read(3, block) == block.size() && block == std::array<int16_t, 6>{32767, -32768, 90, 130, 0, 0},
          "audio mixes both endpoints, clips overflow, and fills gaps with silence");
    timeline.mix(1, mic);
    timeline.mix(3, system);
    timeline.clear_pending();
    check(timeline.read(5, block) == 4 && std::all_of(block.begin(), block.begin() + 4, [](int16_t n) { return n == 0; }),
          "pause drops buffered frames and late packets cannot backfill emitted samples");
    constexpr int64_t wrap = 2 * audio_rate;
    std::vector<int16_t> silence(static_cast<size_t>(wrap) * audio_channels);
    check(timeline.read(wrap, silence) == static_cast<size_t>(wrap - 5) * audio_channels, "audio storage advances over a long hold");
    timeline.mix(wrap, mic);
    check(timeline.read(wrap + 2, block) == 4 && std::equal(mic.begin(), mic.end(), block.begin()), "audio ring wraps without stale samples");
}

void recording_overlay() {
    RecordingInkHistory history;
    Mark step;
    step.tool = Tool::Number;
    step.from = step.to = {5, 6};
    history.push(step, std::nullopt);
    check(history.next_number() == 2, "numbering follows the currently visible annotations");
    step.number = 2;
    history.push(step, media_second);
    const auto laser = history.marks().back();
    check(laser.opacity(media_second) == 1 && laser.opacity(media_second + laser_duration / 2) == 0.5f,
          "laser opacity follows the active recording clock");
    history.undo();
    check(history.can_redo(), "unexpired laser can be redone");
    check(history.expire(media_second + laser_duration) && !history.can_redo(), "expired ink is removed from redo history");
    history.clear();
    history.undo();
    check(history.marks().size() == 1 && history.next_number() == 2, "clear is undoable without restoring expired strokes");
    for (int i = 0; i < 100; ++i) history.push(step, std::nullopt);
    check(history.marks().size() == 80, "live recording bounds the number of marks");
    size_t steps = 0;
    while (history.can_undo()) { history.undo(); ++steps; }
    check(steps == 40, "live recording bounds undo memory");

    const RecordingOverlay ripple{{}, {}, {{{12, 30}, false, media_second}}, {}};
    check(!ripple.visible(media_second - 1) && ripple.visible(media_second), "click begins at its own timestamp");
    check(ripple.evolves(media_second, media_second + ripple_duration) && !ripple.visible(media_second + ripple_duration),
          "a motionless desktop must get a clean frame when a click expires");
    const RecordingOverlay badge{{}, {}, {}, ShortcutBadge{L"Ctrl+C", 10}};
    check(badge.visible(media_second / 2) && !badge.evolves(10, media_second / 2), "a fully visible key badge is static");
    check(badge.evolves(media_second / 2, 10 + badge_duration) && !badge.visible(10 + badge_duration), "badge expires on the media clock");

    for (unsigned key = 0; key <= 255; ++key) {
        check(recording_shortcut_label(key, false, false, false, false).empty(), "bare keys never get echoed");
        check(recording_shortcut_label(key, false, false, true, false).empty(), "shifted typing never gets echoed");
        check(recording_shortcut_label(key, true, false, false, true).empty(), "AltGr must never echo a character");
    }
    check(recording_shortcut_label('C', true, false, false, false) == L"Ctrl+C", "copy badge uses identifier rather than input text");
    check(recording_shortcut_label('S', true, false, true, false) == L"Ctrl+Shift+S", "shift is shown on allowlisted commands");
    check(recording_shortcut_label('D', false, true, false, false) == L"Win+D", "Windows shortcuts can be shown");
    check(recording_shortcut_label('1', true, false, false, false).empty(), "number entry is never echoed");
}

void recording_cursor() {
    Image desktop(4, 4, 0xff204060);
    const CursorShape color{CursorFormat::Color, {2, 2}, 8, {
        0, 0, 0, 0, 0x80, 0x80, 0x80, 128, 0, 0, 0, 255, 255, 255, 255, 255}};
    auto frame = desktop;
    color.draw(frame, {-1, 1}, {4, 4});
    check(frame.row(1)[0] == 0xff506070 && frame.row(2)[0] == 0xffffffff && frame.row(2)[1] == 0xff204060,
          "color cursor clipping and alpha on an opaque desktop");
    check(desktop.row(2)[0] == 0xff204060, "the next static frame can start from clean desktop pixels");
    const CursorShape mask{CursorFormat::MaskedColor, {2, 1}, 8, {0x03, 0x02, 0x01, 0, 0xff, 0xff, 0xff, 0xff}};
    mask.draw(frame, {1, 0}, {4, 4});
    check(frame.row(0)[1] == 0xff010203 && frame.row(0)[2] == 0xffdfbf9f, "masked color uses replace and XOR operations");
    const CursorShape mono{CursorFormat::Monochrome, {4, 1}, 1, {0x30, 0x50}};
    mono.draw(frame, {0, 3}, {4, 4});
    check(frame.row(3)[0] == 0xff000000 && frame.row(3)[1] == 0xffffffff && frame.row(3)[2] == 0xff204060 &&
          frame.row(3)[3] == 0xffdfbf9f, "monochrome includes black, white, transparent and inverted pixels");
    Image scaled(2, 2, 0xff204060);
    color.draw(scaled, {2, 2}, {4, 4});
    check(scaled.row(1)[1] == 0xff204060, "downscaled shape uses capture coordinates");
    color.draw(scaled, {1, 1}, {4, 4});
    check(scaled.row(1)[1] == 0xffffffff, "pointer scales with the capture and does not shift at reduced resolution");
    const CursorShape malformed{CursorFormat::Color, {9, 9}, 4, {255}};
    check(!malformed.valid(), "invalid cursor pitch and buffer length are rejected");
}

struct GifFrame { Rect area; unsigned delay; };

std::vector<GifFrame> gif_frames(std::string_view bytes) {
    check(bytes.starts_with("GIF89a"), "GIF header");
    size_t cursor = 6;
    const auto byte = [&] { return static_cast<unsigned>(static_cast<uint8_t>(bytes.at(cursor++))); };
    const auto word = [&] { const auto low = byte(); return static_cast<int>(low + 256 * byte()); };
    const auto skip_blocks = [&] { while (auto count = byte()) cursor += count; };
    word();
    word();
    const auto screen = byte();
    byte();
    byte();
    if (screen & 128) cursor += 3u << ((screen & 7) + 1);
    std::vector<GifFrame> frames;
    unsigned delay = 0;
    for (;;) {
        const auto block = byte();
        if (block == 0x3b) break;
        if (block == 0x21) {
            if (byte() == 0xf9) {
                check(byte() == 4 && byte() == 4, "GIF keeps previous frame and uses opaque pixels");
                delay = static_cast<unsigned>(word());
                check(word() == 0, "GIF graphic extension ends");
            } else skip_blocks();
            continue;
        }
        check(block == 0x2c, "GIF image descriptor");
        const int x = word(), y = word(), w = word(), h = word();
        const auto flags = byte();
        if (flags & 128) cursor += 3u << ((flags & 7) + 1);
        check(byte() >= 2, "GIF LZW starts at two bits or more");
        skip_blocks();
        frames.push_back({{x, y, x + w, y + h}, delay});
    }
    check(cursor == bytes.size(), "GIF has one complete trailer");
    return frames;
}

void gif(const std::filesystem::path& fixture_dir) {
    std::ostringstream output;
    const Point size{213, 123};
    GifWriter writer(output, size);
    Image first(size.x, size.y, 0xff1278ac);
    Image next = first;
    next.row(10)[11] = 0xfffd008b;
    next.row(11)[12] = 0xffaced00;
    check(writer.add(first, 0), "GIF first frame");
    check(writer.add(first, media_second / 2), "identical GIF frame extends duration");
    check(writer.add(next, media_second), "GIF changed rectangle");
    check(writer.finish(2 * media_second), "GIF flushes final frame");
    const auto data = output.str();
    const auto frames = gif_frames(data);
    check(frames.size() == 2, "GIF duplicate removed");
    check(frames[0].area == first.bounds() && frames[0].delay == 100, "GIF first frame covers full screen");
    check(frames[1].area == Rect{11, 10, 13, 12} && frames[1].delay == 100, "GIF stores only the changed rectangle and timestamp");

    std::ostringstream hold;
    GifWriter held(hold, {3, 3});
    check(held.add(Image(3, 3), 0) && held.finish(700 * media_second), "long static GIF is valid");
    const auto static_frames = gif_frames(hold.str());
    check(static_frames.size() == 2 && static_frames[0].delay == 65535 && static_frames[1].delay == 4465 &&
          static_frames[1].area == Rect{0, 0, 1, 1}, "GIF splits delay fields longer than 655 seconds");

    std::ostringstream photo;
    GifWriter quantized(photo, size);
    Image noise(size.x, size.y);
    uint32_t seed = 7;
    for (auto& color : noise.pixels()) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        color |= seed & 0xffffff;
    }
    check(quantized.add(noise, 0) && quantized.finish(media_second), "GIF quantizes >256 colors and resets its LZW dictionary");
    const auto photo_data = photo.str();
    check(gif_frames(photo_data).size() == 1, "quantized frame has one image block");
    if (!fixture_dir.empty()) {
        std::ofstream(fixture_dir / "patches.gif", std::ios::binary) << data;
        std::ofstream(fixture_dir / "quantized.gif", std::ios::binary) << photo_data;
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        recording_controls();
        recording_region_edits();
        clip_timeline();
        clip_steps();
        clip_speed();
        clip_audio_tempo();
        clip_crop();
        timing_and_pixels();
        recording_source_pixels();
        microphone_delivery();
        audio_timing();
        recording_overlay();
        recording_cursor();
        gif(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{});
        std::cout << "WSnip recording tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
