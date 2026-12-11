#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"

#include <cstdlib>
#include <stdexcept>

namespace {
using namespace wsnip;
constexpr int width = 256, height = 144, origin = 400, end = 21 * 52;
constexpr uint32_t paper = 0xfff7f4e8;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

bool equal(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && std::equal(a.pixels().begin(), a.pixels().end(), b.pixels().begin());
}

ScrollStep view(ScrollStitcher& stitch, const Image& page, int offset, ScrollAxis axis = ScrollAxis::Vertical) {
    auto frame = page.crop({0, offset, width, offset + height});
    if (axis == ScrollAxis::Horizontal) frame = transpose(frame);
    return stitch.ingest(std::move(frame));
}

void capture_history(ScrollStitcher& stitch, const Image& page, ScrollAxis axis = ScrollAxis::Vertical) {
    require(view(stitch, page, origin, axis) == ScrollStep::Started, "start the article midway down");
    for (int offset = 52; offset <= end; offset += 52)
        require(view(stitch, page, origin + offset, axis) == ScrollStep::Extended && stitch.position() == offset,
                "each forward step adds exactly the newly exposed rows");
}
} // namespace

void verify_distant_revisit() {
    const auto page = scroll_fixture::article(width, 1800, 795);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        ScrollStitcher stitch(axis);
        capture_history(stitch, page, axis);
        const auto size = stitch.output_size();
        require(view(stitch, page, origin + 19, axis) == ScrollStep::Revisited && stitch.position() == 19,
                "a jump back over seven viewports locates an unsampled offset in the retained article");
        require(stitch.output_size() == size, "revisiting leaves the assembled dimensions intact");
        for (int offset : {-37, -91})
            require(view(stitch, page, origin + offset, axis) == ScrollStep::Extended && stitch.position() == offset,
                    "a reversal past the initial selection prepends the new rows");
        auto result = stitch.finish();
        if (axis == ScrollAxis::Horizontal) result = transpose(result);
        require(equal(result, page.crop({0, origin - 91, width, origin + end + height})),
                "the export after a distant revisit and reversal matches every article pixel");
        require(view(stitch, page, origin + end - 7, axis) == ScrollStep::Revisited && stitch.position() == end - 7,
                "a jump forward from a negative viewport recovers the far end of the article");
    }
}

void verify_ambiguous_revisit() {
    auto page = scroll_fixture::article(width, 1800, 795);
    constexpr int copy = 850, first = 65;
    for (int y = 0; y < height; ++y) std::copy_n(page.row(origin + first + y), width, page.row(origin + copy + y));
    for (bool transient_row : {false, true}) {
        if (transient_row) {
            auto row = page.row(origin + copy + 63);
            for (int x = 0; x < width; ++x) row[x] = x % 2 ? 0xff000000 : 0xffffffff;
        }
        ScrollStitcher stitch;
        capture_history(stitch, page);
        const auto known = stitch.finish();
        for (int i = 0; i < 2; ++i)
            require(view(stitch, page, origin + copy) == ScrollStep::LostOverlap && stitch.position() == end,
                    "identical viewports at two historical offsets leave the last known viewport in place");
        require(equal(stitch.finish(), known), "an ambiguous revisit cannot modify the export");
        require(view(stitch, page, origin + first + 33) == ScrollStep::Revisited && stitch.position() == first + 33,
                "showing the following unique paragraph resolves the ambiguous revisit");
        require(stitch.undo() && equal(stitch.finish(), page.crop({0, origin, width, origin + end - 52 + height})),
                "the next undo still removes the last extension, not the revisit");
    }
}

void verify_sparse_fling() {
    constexpr int rows = 510;
    auto page = scroll_fixture::article(width, rows, 937);
    for (int y = 0; y < rows; ++y)
        if ((y / 17) % 3) std::fill_n(page.row(y), width, paper);
    for (bool reverse : {false, true}) {
        ScrollStitcher stitch;
        for (int y : {0, 81, 167, 249, 334}) view(stitch, page, reverse ? 334 - y : y);
        require(equal(stitch.finish(), page.crop({0, 0, width, 334 + height})),
                "a shared line of print fixes the exact whitespace above and below it in either direction");
    }
    page = scroll_fixture::article(width, rows, 937);
    constexpr int blank_start = 169, blank_end = 215, last = 280;
    std::fill(page.row(blank_start), page.row(blank_end), paper);
    for (bool reverse : {false, true}) {
        const Image original = page.crop({0, 0, width, last + height});
        Image source = original;
        if (reverse) for (int y = 0; y < source.height(); ++y)
            std::copy_n(original.row(y), width, source.row(source.height() - 1 - y));
        ScrollStitcher stitch;
        for (int offset : {0, 60, 182, 242, last}) view(stitch, source, reverse ? last - offset : offset);
        auto result = stitch.finish();
        const int delta = result.height() - original.height();
        require(result.width() == width && std::abs(delta) <= 24, "a blank-only overlap estimates just the length of the gap");
        for (int y = 0; y < result.height(); ++y) {
            const int row = reverse ? result.height() - 1 - y : y;
            const auto expected = original.row(y < blank_start ? y : y >= blank_end + delta ? y - delta : blank_start);
            require(std::equal(expected, expected + width, result.row(row)),
                    "every original row either side of the single blank seam appears exactly once");
        }
    }
    // The pending frame would fit, but adding the following frame would exceed the cap.
    ScrollStitcher bounded(ScrollAxis::Vertical, 340);
    for (int offset : {0, 60, 182}) view(bounded, page, offset);
    require(view(bounded, page, 242) == ScrollStep::Limit && bounded.position() == 60 &&
            equal(bounded.finish(), page.crop({0, 0, width, 60 + height})),
            "reject both halves of a blank bridge when the second extension exceeds the limit");
    require(bounded.undo() && !bounded.can_undo(), "a rejected bridge adds no undo steps");

    // A fine mark at the right edge of the selection is still document content.
    page.row(200)[width - 1] = 0xff111111;
    ScrollStitcher marked;
    for (int offset : {0, 60, 182}) view(marked, page, offset);
    require(view(marked, page, 242) == ScrollStep::LostOverlap && marked.position() == 60,
            "the rightmost pixel breaks a purported solid overlap");

}
