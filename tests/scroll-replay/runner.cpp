#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {
using namespace wsnip;

// The driver supplies only viewport pixels, input activity and selection geometry.
// Browser offsets never reach the matcher.
int read_number() {
    unsigned char bytes[4];
    if (std::fread(bytes, 1, 4, stdin) != 4) throw std::runtime_error("Missing header");
    const auto value = bytes[0] | (unsigned(bytes[1]) << 8) | (unsigned(bytes[2]) << 16) | (unsigned(bytes[3]) << 24);
    if (value > 32768) throw std::runtime_error("Header outside supported bounds");
    return static_cast<int>(value);
}

// Compare only the center third of selected rows at their first extension.
// Repaired overlays and deduplicated toolbars can change these pixels too.
uint64_t fingerprint(const Image& image, int y) {
    const auto* pixels = image.row(y);
    uint64_t hash = 14695981039346656037ull;
    for (int x = image.width() / 3; x < image.width() - image.width() / 3; ++x)
        hash = (hash ^ pixels[x]) * 1099511628211ull;
    return hash;
}

struct Trial {
    ScrollStitcher stitch;
    ScrollCapturePlan plan;
    Rect selected, alignment;
    int low{}, high{};
    std::vector<std::pair<int, uint64_t>> rows;
    bool gap{};

    Trial(Rect client, int dpi) {
        const int first = read_number(), last = read_number();
        if (last > client.height() || last - first < 48) throw std::runtime_error("Invalid crop");
        const Rect area{0, first, client.width(), last};
        plan = scroll_capture_plan(area, client, dpi, ScrollAxis::Vertical);
        selected = area.offset(0, -plan.extent.top);
        alignment = plan.alignment.offset(0, -plan.extent.top);
    }
    void sample(const Image& source, bool active) {
        auto frame = source.crop(plan.extent);
        const auto start = std::chrono::steady_clock::now();
        // A recording cannot force a new DWM read. Treat a mixed scan as
        // persisting through the resample and wait for the next frame.
        const bool mixed = active && stitch.needs_border_resample(frame, selected) &&
                           stitch.mixed_scroll_positions(frame, selected);
        const auto step = mixed ? std::nullopt : stitch.observe_capture(std::move(frame), selected, active, alignment);
        const auto duration = std::chrono::steady_clock::now() - start;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
        const auto preview = stitch.preview(0, 0);
        const int pos = stitch.position();
        gap |= preview.gap_count != 0;
        if (step == ScrollStep::Started || step == ScrollStep::Extended) {
            for (int y = 0; y < selected.height(); ++y) {
                const int target = pos + y;
                if (step == ScrollStep::Started || target < low || target >= high + selected.height())
                    rows.emplace_back(target, fingerprint(source, plan.extent.top + selected.top + y));
            }
            low = std::min(low, pos);
            high = std::max(high, pos);
        }
        const int state = step ? static_cast<int>(*step) : (mixed ? -2 : -1);
        std::printf("%d %d %d %d %lld ", state, pos, preview.output_size.y,
                    preview.gap_count ? 1 : 0, static_cast<long long>(us));
    }
    void verify() {
        const auto size = stitch.output_size();
        const auto image = stitch.take_output();
        if (image.empty() || image.height() != size.y || image.width() != size.x)
            throw std::runtime_error("Export and preview disagree");
        int checked = 0, changed = 0;
        if (!gap && image.height() == high - low + selected.height()) {
            for (const auto& [pos, key] : rows) {
                if (pos < low || pos - low >= image.height()) throw std::runtime_error("Export row out of range");
                ++checked;
                if (key != fingerprint(image, pos - low)) ++changed;
            }
        }
        std::printf("%d %d ", checked, changed);
    }
};

int replay() {
    const int width = read_number(), height = read_number(), dpi = read_number();
    const int frames = read_number(), modes = read_number();
    if (width < 32 || height < 48 || dpi < 48 || dpi > 768 || !modes || modes > 4 || !frames ||
        width > 8 * 1024 * 1024 / height) throw std::runtime_error("Invalid recording dimensions");
    Image pixels(width, height);
    std::deque<Trial> trials;
    for (int i = 0; i < modes; ++i) trials.emplace_back(pixels.bounds(), dpi);
    for (int i = 0; i < frames; ++i) {
        const int active = std::fgetc(stdin);
        if ((active != 0 && active != 1) || std::fread(pixels.row(0), 1, pixels.pixels().size_bytes(), stdin) != pixels.pixels().size_bytes())
            throw std::runtime_error("Incomplete frame");
        for (auto& trial : trials) trial.sample(pixels, active != 0);
        std::putchar('\n');
        std::fflush(stdout);
    }
    for (auto& trial : trials) trial.verify();
    std::putchar('\n');
    return 0;
}
} // namespace

void benchmark_scroll();
void check_wheel_delivery();

int main(int argc, char** argv) {
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 2;
#endif
    try {
        if (argc == 1) return replay();
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark") benchmark_scroll();
        else if (argc == 2 && std::string_view(argv[1]) == "--check-wheel") check_wheel_delivery();
        else throw std::runtime_error("Expected a frame stream on stdin, --benchmark or --check-wheel");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
