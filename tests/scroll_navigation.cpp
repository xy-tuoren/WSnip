#include "core/scroll_stitcher.hpp"
#include "scroll_sticky_directory_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;

void insist(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verify_stopping_menu() {
    using Page = scroll_fixture::FirstFlingDirectory;
    constexpr int w = Page::width, edge = Page::edge;
    constexpr int travel = 127, jump = 252, advance = 88, end = jump + advance;
    constexpr Rect crop{0, 54, w, 150};
    constexpr uint32_t banner = 0xff101519u;
    Page page;
    for (int y = 0; y < travel; ++y) std::fill_n(page.page.row(y), edge, banner);
    const auto original = page.frame(0);
    const auto middle = page.frame(jump, travel);
    const auto stopped = page.frame(end, travel);
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        auto orient = [&](Image pixels) {
            if (right) pixels.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(pixels) : std::move(pixels);
        };
        auto feed = [&](ScrollStitcher& stitch, const Image& image) {
            return stitch.ingest_capture(orient(image), scroll_axes(crop, axis));
        };
        const auto verify = [&](ScrollStitcher& stitch, int position) {
            insist(stitch.position() == position, "follow the faster article after the menu stops");
            auto page_rows = page.page.crop({0, crop.top, w, crop.bottom + position});
            for (int y = crop.height() + travel; y < page_rows.height(); ++y)
                std::fill_n(page_rows.row(y), edge, Page::background);
            const auto expected = orient(std::move(page_rows));
            const auto check = [&](const Image& output) {
                insist(expected.bounds() == output.bounds(), "preserve both lengths after a late directory");
                const auto diff = std::ranges::mismatch(expected.pixels(), output.pixels());
                if (diff.in1 != expected.pixels().end()) {
                    const auto index = diff.in1 - expected.pixels().begin();
                    throw std::runtime_error("keep the banner and its pinned menu once at offset " +
                        std::to_string(position) + ", pixel " + std::to_string(index % expected.width()) + "," +
                        std::to_string(index / expected.width()));
                }
            };
            check(stitch.finish());
            check(stitch.preview(w, crop.height() + position).image);
        };
        ScrollStitcher stitch(axis);
        feed(stitch, original);
        feed(stitch, middle);
        insist(!stitch.can_undo(), "a slower directory requires a third frame");
        verify(stitch, 0);
        feed(stitch, stopped);
        verify(stitch, end);
        feed(stitch, page.frame(end + 55, travel));
        verify(stitch, end + 55);
        insist(stitch.undo(), "undo motion past a pinned menu");
        verify(stitch, end);
        insist(stitch.undo(), "undo the pinned menu together with its first two steps");
        verify(stitch, 0);
        ScrollStitcher limited(axis, crop.height() + end - 1);
        feed(limited, original);
        feed(limited, middle);
        feed(limited, stopped);
        verify(limited, 0);
        for (int fault = 0; fault < 6; ++fault) {
            auto a = original, b = middle, c = stopped;
            if (fault == 0) a.row(crop.bottom + 11)[edge / 2] ^= 1u;
            if (fault == 1) b.row(crop.top - 3)[edge - 1] ^= 1u;
            if (fault == 2) c.row(crop.bottom + 6)[edge / 2] ^= 1u;
            if (fault == 3) c = page.frame(end, travel + 25);
            if (fault == 4) b.row(20)[w / 2] ^= 1u;
            if (fault == 5) c.row(crop.top + 9)[w - 11] ^= 1u;
            ScrollStitcher unsafe(axis);
            feed(unsafe, a);
            feed(unsafe, b);
            feed(unsafe, c);
            if (unsafe.can_undo()) throw std::runtime_error("do not bridge damaged menu " + std::to_string(fault));
            verify(unsafe, 0);
        }
    }
}

void verify_margin_in_gap() {
    using Page = scroll_fixture::FirstFlingDirectory;
    constexpr int w = Page::width, h = Page::height, jump = 338, last = jump + 56;
    Page page;
    // Neither selection intersects the overlap. The last article column
    // has enough text only near the top of that shared strip.
    for (int y = jump + h / 5; y < h; ++y) std::fill_n(page.page.row(y) + w - 80, 80, Page::background);
    for (bool damaged : {false, true}) for (int direction : {1, -1}) {
        const int begin = direction > 0 ? 0 : last;
        const int side = direction > 0 ? Page::lag : 0;
        ScrollStitcher stitch;
        stitch.ingest_capture(page.frame(begin), Page::selected);
        auto mid = page.frame(begin + direction * jump, side);
        if (damaged) mid.row(direction > 0 ? 66 : jump + 66)[w / 2] ^= 1u;
        stitch.ingest_capture(std::move(mid), Page::selected);
        insist(!stitch.can_undo(), "wait for a second sighting of the sidebar");
        stitch.ingest_capture(page.frame(begin + direction * last, side), Page::selected);
        if (damaged) {
            insist(!stitch.can_undo(), "the entire shared article must agree between disjoint crops");
            continue;
        }
        insist(stitch.position() == direction * last, "a blank margin cannot hide the other end of the overlap");
        auto output = stitch.finish();
        for (int y = 0; y < output.height(); ++y) {
            const auto* row = page.page.row(Page::selected.top + y);
            insist(std::equal(row + Page::edge, row + w, output.row(y) + Page::edge), "keep the entire gap in order");
        }
    }
}
} // namespace

void verify_scroll_navigation() {
    verify_stopping_menu();
    verify_margin_in_gap();
}
