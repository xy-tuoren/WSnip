#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"
#include "../scroll_edge_fixture.hpp"
#include "../scroll_article_fixture.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace wsnip;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void report(const char* label, std::vector<double>& samples) {
    std::sort(samples.begin(), samples.end());
    const auto n = samples.size();
    const double median = (samples[(n - 1) / 2] + samples[n / 2]) / 2;
    std::printf(" %s=%.3f/%.3f", label, median, samples[(n * 95 - 1) / 100]);
}

// The native capture is already mapped. Alternate the old copy and
// ingestion path with the direct comparison against the frozen view.
void measure_stationary(ScrollAxis axis, bool whole) {
    constexpr int w = 1920, h = 1080;
    const auto source = scroll_fixture::article(w, h, 24918);
    const auto selected = whole ? source.bounds() :
        axis == ScrollAxis::Vertical ? Rect{0, 480, w, 600} : Rect{900, 0, 1020, h};
    ScrollStitcher stitch(axis);
    if (stitch.observe_capture(source, selected, true) != ScrollStep::Started)
        throw std::runtime_error("Missing stationary reference");
    std::vector<double> copy, compare;
    const auto sample = [&](bool direct, bool measure) {
        const auto start = Clock::now();
        if (direct) {
            const auto ref = stitch.capture_reference(selected);
            if (!ref.image || !ref.image->matches_bgrx(w, h, source.pixels(), w, ref.transposed))
                throw std::runtime_error("Stationary image was not recognized");
        } else {
            auto frame = Image::from_bgrx(w, h, source.pixels());
            if (stitch.observe_capture(std::move(frame), selected, true) != ScrollStep::Unchanged)
                throw std::runtime_error("Stationary image changed the scroll position");
        }
        const auto ms = elapsed_ms(start);
        if (measure) (direct ? compare : copy).push_back(ms);
    };
    for (int pass = 0; pass < 44; ++pass) {
        sample(pass % 2 == 0, pass >= 4);
        sample(pass % 2 == 1, pass >= 4);
    }
    const auto result = stitch.take_output();
    const auto expected = source.crop(selected);
    if (result.bounds() != expected.bounds() || !std::ranges::equal(result.pixels(), expected.pixels()))
        throw std::runtime_error("Stationary benchmark changed the exported pixels");
    std::printf("stationary %s %s", axis == ScrollAxis::Vertical ? "vertical" : "horizontal", whole ? "whole" : "strip");
    report("copy+ingest", copy);
    report("compare", compare);
    std::putchar('\n');
}

void measure(const Image& original, Rect window, Rect selection, bool steady) {
    constexpr std::array varied{27, 43, 62, 60};
    constexpr int steps = 100;
    const auto plan = scroll_capture_plan(selection, window, 96, ScrollAxis::Vertical);
    const auto selected = selection.offset(0, -plan.extent.top);
    const auto band = plan.alignment.offset(0, -plan.extent.top);
    std::vector<double> ingest, preview;
    ScrollStitcher stitch;
    int offset = 0;
    for (int i = 0; i <= steps; ++i) {
        if (i) offset += steady ? 48 : varied[(i - 1) % varied.size()];
        auto frame = original.crop(plan.extent.offset(0, offset));
        const auto begin = Clock::now();
        const auto step = stitch.observe_capture(std::move(frame), selected, true, band);
        const double ms = elapsed_ms(begin);
        if (i) ingest.push_back(ms);
        if (step != (i ? ScrollStep::Extended : ScrollStep::Started) || stitch.position() != offset)
            throw std::runtime_error("The benchmark lost alignment");
        if (i % 3 == 0) {
            const auto start = Clock::now();
            const auto image = stitch.preview(220, 500);
            preview.push_back(elapsed_ms(start));
            if (image.image.empty() || image.gap_count || image.output_size.y != offset + selection.height())
                throw std::runtime_error("Unexpected preview size or gap");
        }
    }
    const auto start = Clock::now();
    const auto result = stitch.finish();
    const auto ms = elapsed_ms(start);
    if (result.width() != original.width() || result.height() != selection.height() + offset ||
        !std::equal(result.pixels().begin(), result.pixels().end(), original.row(selection.top)))
        throw std::runtime_error("Export differs from the original document");
    std::printf("%s crop=%d verified=%dx%d", steady ? "steady" : "varied", selection.height(), result.width(), result.height());
    report("ingest", ingest);
    report("preview", preview);
    std::printf(" export=%.3f\n", ms);
}

void measure_repeated_search(int width, int height) {
    using namespace scroll_detail;
    const Rect window{0, 0, width, height};
    const Rect crop{0, height / 4, width, height / 4 + 120};
    const int distance = height / 5;
    for (const char* layout : {"blank", "column", "text", "texture"}) {
        const std::string_view kind(layout);
        auto page = kind == "texture" ? scroll_fixture::test_texture(width, height + distance)
                                       : scroll_fixture::article(width, height + distance, 731);
        const int border = kind == "blank" ? width / 2 : kind == "column" ? width * 3 / 8 : 0;
        for (int y = 0; y < page.height(); ++y) {
            std::fill_n(page.row(y), border, 0xffffffffu);
            std::fill_n(page.row(y) + width - border, border, 0xffffffffu);
        }
        const auto previous = page.crop(window);
        const auto current = page.crop(window.offset(0, distance));
        std::vector<double> samples;
        ContextKeyCache anchor;
        for (int i = 0; i < 145; ++i) {
            ContextKeyCache next;
            const auto start = Clock::now();
            const auto result = measure_motion({previous, window, &anchor}, {current, window, &next}, crop);
            const auto ms = elapsed_ms(start);
            if (i >= 5) samples.push_back(ms);
            if (kind == "blank" ? result.dy.has_value() : result.dy != distance)
                throw std::runtime_error("Unexpected displacement during repeated search");
        }
        std::printf("%dx%d %s", width, height, layout);
        report("search", samples);
        std::putchar('\n');
    }
}

void measure_export(const Image& original, ScrollAxis axis) {
    constexpr int window = 900, distance = 400;
    ScrollStitcher stitch(axis);
    const auto oriented = [axis](const Image& frame) {
        return axis == ScrollAxis::Vertical ? frame : transpose(frame);
    };
    for (int y = 0; y <= original.height() - window; y += distance) {
        const auto step = stitch.ingest(oriented(original.crop({0, y, original.width(), y + window})));
        if (step != (y ? ScrollStep::Extended : ScrollStep::Started) || stitch.position() != y)
            throw std::runtime_error("Unexpected position before export");
    }
    const auto expected = oriented(original);
    std::vector<double> samples;
    for (int i = 0; i < 5; ++i) {
        const auto start = Clock::now();
        const auto result = stitch.finish();
        samples.push_back(elapsed_ms(start));
        if (result.bounds() != expected.bounds() ||
            !std::equal(result.pixels().begin(), result.pixels().end(), expected.pixels().begin()))
            throw std::runtime_error("Export differs from the original pixels");
    }
    std::printf("%s verified=%dx%d", axis == ScrollAxis::Vertical ? "vertical" : "horizontal",
                expected.width(), expected.height());
    report("export", samples);
    std::putchar('\n');
}
} // namespace

void benchmark_scroll() {
    constexpr Rect window{0, 0, 1600, 900};
    constexpr Rect strip{0, 390, 1600, 510};
    const auto original = scroll_fixture::article(window.width(), window.height() + 4800, 21738);
    std::puts("1600x900, 100 scroll steps. Ingest and preview median/P95, one export. All values in ms.");
    for (bool steady : {true, false}) {
        measure(original, window, strip, steady);
        measure(original, window, window, steady);
    }
    std::puts("140 repeated searches from one anchor, median/P95 in ms.");
    measure_repeated_search(1200, 800);
    measure_repeated_search(2560, 1440);
    std::puts("1920x1080, 40 stationary readbacks per path, median/P95 in ms.");
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool whole : {false, true}) measure_stationary(axis, whole);
    std::puts("Five repeated exports, median/maximum in ms.");
    measure_export(original, ScrollAxis::Vertical);
    measure_export(original, ScrollAxis::Horizontal);
}
