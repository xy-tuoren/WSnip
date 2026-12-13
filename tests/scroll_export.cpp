#include "win/scroll_export.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace wsnip;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int releases{};
void release(void* data) noexcept {
    ++releases;
    delete[] static_cast<uint32_t*>(data);
}

void external_pixels() {
    {
        Image::Buffer buffer{new uint32_t[4]{0x12345678u, 2, 3, 4}, {release}};
        const auto* source = buffer.get();
        auto adopted = Image::from_buffer(2, 2, 4, std::move(buffer));
        check(adopted.row(0) == source && adopted.row(1)[1] == 4, "reuse the original storage");
        const auto copy = adopted;
        Image assigned;
        assigned = adopted;
        adopted.make_opaque();
        adopted.flip_horizontal();
        check(adopted.row(0)[1] == 0xff345678u && copy.row(0)[0] == 0x12345678u &&
              assigned.row(0)[0] == 0x12345678u, "ordinary image copies own independent pixels");
        auto moved = std::move(adopted);
        check(adopted.empty() && moved.row(0) == source && releases == 0, "move transfers ownership once");
        check(moved.crop({1, 0, 2, 2}).row(1)[0] == 0xff000003u, "crop from an external row");
        moved = assigned;
        check(releases == 1 && moved.pixels()[0] == 0x12345678u, "assignment releases the former allocation");
    }
    auto simple = Image::from_buffer(1, 1, 1, Image::Buffer{new uint32_t[1]{0xff123456u}});
    check(simple.row(0)[0] == 0xff123456u, "default buffer owns an ordinary pixel array");
    bool rejected = false;
    try { (void)Image::from_buffer(2, 2, 3, Image::Buffer{new uint32_t[3], {release}}); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected && releases == 2, "reject and free an incomplete buffer");
}

uint32_t pixel(int x, int y) {
    auto value = (x + 1u) * 0x71b03c23u + (y + 74u) * 0x9e3779b9u;
    value = (value ^ (value >> 16)) * 0x297a2d39u;
    return 0xff000000u | ((value ^ (value >> 13)) & 0xffffffu);
}

Image frame(int width, int height, int offset, ScrollAxis axis) {
    Image source(width, height);
    for (int y = 0; y < height; ++y) {
        auto* row = source.row(y);
        for (int x = 0; x < width; ++x) row[x] = pixel(x, y + offset);
    }
    return axis == ScrollAxis::Horizontal ? transpose(source) : std::move(source);
}

void allocation_failure(ScrollAxis axis) {
    struct Failing final : ScrollOutputBuffer {
        std::vector<uint32_t> content;
        int calls{};
        int begin(Point size, ScrollAxis) override {
            content.resize(static_cast<size_t>(size.x) * size.y);
            return 37;
        }
        uint32_t* prepare(int, int) override { return ++calls == 3 ? nullptr : content.data(); }
        Image finish() override { throw std::runtime_error("a partial image must never escape"); }
    } store;
    ScrollStitcher tracker(axis);
    tracker.ingest(frame(192, 180, 0, axis));
    check(tracker.ingest(frame(192, 180, 64, axis)) == ScrollStep::Extended, "prepare a two-strip image");
    bool failed = false;
    try { (void)tracker.take_output(&store); }
    catch (const std::bad_alloc&) { failed = true; }
    check(failed && store.calls == 3 && tracker.finish().empty(), "discard a partially written session");
    check(tracker.ingest(frame(192, 180, 0, axis)) == ScrollStep::Started, "start again after allocation failure");
    const auto expected = tracker.finish();
    const auto actual = win::export_scroll(tracker);
    check(actual.bounds() == expected.bounds() && std::ranges::equal(actual.pixels(), expected.pixels()),
          "single-frame export after failure");
}

PROCESS_MEMORY_COUNTERS footprint() {
    PROCESS_MEMORY_COUNTERS stats{};
    stats.cb = sizeof(stats);
    check(GetProcessMemoryInfo(GetCurrentProcess(), &stats, sizeof(stats)) != FALSE, "read benchmark counters");
    return stats;
}

// Run a single sample per process. Peak counters include capture, but
// neither an extra reference image nor the subsequent verification loop.
void capture(std::string_view mode, bool benchmark, bool snapshot = false) {
    const bool across = mode == "across";
    const auto axis = across ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
    const int width = benchmark ? (across ? 1440 : 2560) : 1051;
    const int height = benchmark ? 1440 : 337;
    const int step = benchmark ? 360 : 127;
    const int count = benchmark ? (mode == "single" ? 0 : 56) : 62;
    const Rect area = mode == "short" ? Rect{0, 600, width, 840} : Rect{0, 0, width, height};
    const int length = count * step + area.height();
    ScrollStitcher tracker(axis);
    const auto add = [&](int index) {
        auto source = frame(width, height, index * step, axis);
        const auto bounds = source.bounds();
        const auto status = tracker.ingest_capture(std::move(source), scroll_axes(area, axis), bounds);
        check(status != ScrollStep::Limit && status != ScrollStep::LostOverlap, "track every generated viewport");
    };
    if (mode == "fold") {
        for (int i = count / 2; i >= 0; --i) add(i);
        for (int i = 1; i <= count; ++i) add(i);
    } else {
        for (int i = 0; i <= count; ++i) add(mode == "up" ? count - i : i);
    }
    const auto before = benchmark ? footprint() : PROCESS_MEMORY_COUNTERS{};
    const auto start = std::chrono::steady_clock::now();
    const auto image = snapshot ? tracker.finish() : win::export_scroll(tracker);
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    const auto after = benchmark ? footprint() : PROCESS_MEMORY_COUNTERS{};
    check(image.width() == (across ? length : width) && image.height() == (across ? width : length), "export dimensions");
    check(snapshot || (!tracker.can_undo() && tracker.finish().empty()), "release the consumed session");
    for (int y = 0; y < length; ++y) for (int x = 0; x < width; ++x) {
        const auto got = across ? image.row(x)[y] : image.row(y)[x];
        check(got == pixel(x, y + area.top), "exported pixel differs from the original row");
    }
    if (!benchmark) return;
    constexpr double mib = 1024.0 * 1024.0;
    std::printf("%s %dx%d, peak working set %.2f -> %.2f MiB, peak commit %.2f -> %.2f MiB, %.3f ms, exact\n",
                snapshot ? "snapshot" : "final", image.width(), image.height(),
                before.PeakWorkingSetSize / mib, after.PeakWorkingSetSize / mib,
                before.PeakPagefileUsage / mib, after.PeakPagefileUsage / mib, elapsed.count());
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 1) {
            external_pixels();
            for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) allocation_failure(axis);
            // Neither dimension is a multiple of a page, copy tile or batch.
            capture("up", false);
            capture("across", false);
            std::puts("Large vertical and horizontal exports, buffer lifetime and recovery passed");
            return 0;
        }
        if ((argc == 3 || (argc == 4 && std::string_view(argv[3]) == "--snapshot")) &&
            std::string_view(argv[1]) == "--benchmark") {
            const std::string_view mode = argv[2];
            for (const auto sample : {"down", "up", "short", "fold", "across", "single"}) {
                if (mode != sample) continue;
                capture(mode, true, argc == 4);
                return 0;
            }
        }
        std::fputs("Expected --benchmark down|up|short|fold|across|single [--snapshot]\n", stderr);
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
