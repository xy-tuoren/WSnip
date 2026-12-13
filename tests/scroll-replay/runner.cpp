#include "core/scroll_stitcher.hpp"

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <deque>
#include <optional>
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

// A regression outside the center third leaves every row audit unchanged.
// Include the shape and all BGRA pixels, even for a capture containing gaps.
uint64_t image_fingerprint(const Image& image) {
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&](uint32_t word) { hash = (hash ^ word) * 1099511628211ull; };
    mix(static_cast<uint32_t>(image.width()));
    mix(static_cast<uint32_t>(image.height()));
    for (uint32_t pixel : image.pixels()) mix(pixel);
    return hash;
}

struct Trial {
    ScrollStitcher stitch;
    ScrollCapturePlan plan;
    Rect selected, alignment;
    int low{}, high{};
    std::vector<std::pair<int, uint64_t>> rows;
    struct Observation {
        int position;
        std::vector<uint64_t> keys;
    };
    std::vector<Observation> observations;
    bool audit{}, complete{true};
    bool gap{};

    Trial(Rect client, int dpi, bool row_audit) : audit(row_audit) {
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
        const auto ref = stitch.capture_reference(selected);
        const bool repeat = ref.image && ref.image->matches_bgrx(frame.width(), frame.height(), frame.pixels(), 0, ref.transposed);
        // A recording cannot force a new DWM read. Treat a mixed scan as
        // persisting through the resample and wait for the next frame.
        const bool mixed = !repeat && active && stitch.needs_border_resample(frame, selected) &&
                           stitch.mixed_scroll_positions(frame, selected);
        std::optional<ScrollStep> step;
        if (repeat && active) step = ScrollStep::Unchanged;
        if (!repeat && !mixed) step = stitch.observe_capture(std::move(frame), selected, active, alignment);
        const auto duration = std::chrono::steady_clock::now() - start;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
        const auto preview = stitch.preview(0, 0);
        const int pos = stitch.position();
        gap |= preview.gap_count != 0;
        // Optional replay-only evidence. Stay outside the timed region and
        // never send the browser's reference positions to the stitcher.
        const int first = plan.extent.top + selected.top;
        if (audit && !gap && complete &&
            (step == ScrollStep::Started || step == ScrollStep::Revisited || step == ScrollStep::Extended)) {
            constexpr size_t max_keys = 2 * 1024 * 1024; // 16 MiB of row keys per selection.
            if (observations.size() >= max_keys / selected.height()) {
                observations.clear();
                complete = false;
            } else {
                auto& saved = observations.emplace_back();
                saved.position = pos;
                saved.keys.reserve(selected.height());
                for (int y = 0; y < selected.height(); ++y) saved.keys.push_back(fingerprint(source, first + y));
            }
        }
        if (step == ScrollStep::Started || step == ScrollStep::Extended) {
            for (int y = 0; y < selected.height(); ++y) {
                const int target = pos + y;
                if (step == ScrollStep::Started || target < low || target >= high + selected.height())
                    rows.emplace_back(target, audit && complete && !gap ? observations.back().keys[y]
                                                                       : fingerprint(source, first + y));
            }
            low = std::min(low, pos);
            high = std::max(high, pos);
        }
        const int state = step ? static_cast<int>(*step) : (mixed ? -2 : -1);
        std::printf("%d %d %d %d %lld ", state, pos, preview.output_size.y,
                    preview.gap_count ? 1 : 0, static_cast<long long>(us));
    }
    void verify(bool hash_image) {
        const auto size = stitch.output_size();
        const auto image = stitch.take_output();
        if (image.empty() || image.height() != size.y || image.width() != size.x)
            throw std::runtime_error("Export and preview disagree");
        int checked = 0, changed = 0;
        std::vector<uint64_t> exported;
        std::vector<bool> unresolved;
        if (!gap && image.height() == high - low + selected.height()) {
            if (audit && complete) {
                exported.resize(image.height());
                unresolved.resize(image.height());
            }
            for (const auto& [pos, key] : rows) {
                if (pos < low || pos - low >= image.height()) throw std::runtime_error("Export row out of range");
                ++checked;
                const auto actual = fingerprint(image, pos - low);
                if (actual == key) continue;
                ++changed;
                if (!exported.empty()) {
                    exported[pos - low] = actual;
                    unresolved[pos - low] = true;
                }
            }
        }
        std::printf("%d %d ", checked, changed);
        if (audit) {
            int unseen = exported.empty() ? -1 : changed;
            for (const auto& saved : observations) {
                if (unseen <= 0) break;
                for (int y = 0; y < selected.height(); ++y) {
                    const int index = saved.position - low + y;
                    if (index < 0 || index >= image.height() || !unresolved[index] || saved.keys[y] != exported[index]) continue;
                    unresolved[index] = false;
                    --unseen;
                }
            }
            std::printf("%d ", unseen);
        }
        if (hash_image) std::printf("%llu ", static_cast<unsigned long long>(image_fingerprint(image)));
    }
};

int replay(bool row_audit, bool hash_image) {
    const int width = read_number(), height = read_number(), dpi = read_number();
    const int frames = read_number(), modes = read_number();
    if (width < 32 || height < 48 || dpi < 48 || dpi > 768 || !modes || modes > 4 || !frames ||
        width > 8 * 1024 * 1024 / height) throw std::runtime_error("Invalid recording dimensions");
    Image pixels(width, height);
    std::deque<Trial> trials;
    for (int i = 0; i < modes; ++i) trials.emplace_back(pixels.bounds(), dpi, row_audit);
    for (int i = 0; i < frames; ++i) {
        const int active = std::fgetc(stdin);
        if ((active != 0 && active != 1) || std::fread(pixels.row(0), 1, pixels.pixels().size_bytes(), stdin) != pixels.pixels().size_bytes())
            throw std::runtime_error("Incomplete frame");
        for (auto& trial : trials) trial.sample(pixels, active != 0);
        std::putchar('\n');
        std::fflush(stdout);
    }
    for (auto& trial : trials) trial.verify(hash_image);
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
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark") benchmark_scroll();
        else if (argc == 2 && std::string_view(argv[1]) == "--check-wheel") check_wheel_delivery();
        else {
            bool audit = false, hash_image = false;
            for (int i = 1; i < argc; ++i) {
                const std::string_view option(argv[i]);
                if (option == "--row-audit" && !audit) audit = true;
                else if (option == "--image-hash" && !hash_image) hash_image = true;
                else throw std::runtime_error("Expected replay options --row-audit and/or --image-hash");
            }
            return replay(audit, hash_image);
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
