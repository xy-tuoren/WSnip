#include "core/gif_writer.hpp"
#include "core/audio_timeline.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

using namespace wsnip;

namespace {
void check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

void timing_and_pixels() {
    RecordingOptions options;
    check(recording_size({2561, 1441}, options) == Point{1920, 1080}, "HD preserves aspect and makes NV12 dimensions even");
    check(recording_size({47, 51}, options) == Point{46, 50}, "odd dimensions crop by one pixel");
    check(recording_size({1, 21}, options) == Point{}, "subpixel chroma regions are rejected");
    options.frames_per_second = 0;
    check(recording_rate(options, 144) == 120 && recording_rate(options, 75) == 75, "display rate is bounded");
    options.format = RecordingFormat::Gif;
    check(recording_size({125, 155}, options) == Point{125, 155}, "GIF preserves odd dimensions");
    check(recording_rate(options, 144) == 12, "GIF sampling uses the selected quality budget");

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
    const auto cropped = scale_recording_frame(Image(5, 4, 0xffccee00), {4, 4});
    check(cropped.bounds() == Rect{0, 0, 4, 4} && cropped.pixels()[0] == 0xffccee00, "even-side crop retains native pixels");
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
        timing_and_pixels();
        audio_timing();
        gif(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{});
        std::cout << "WSnip recording tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
