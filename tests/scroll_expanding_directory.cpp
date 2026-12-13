#include "core/scroll_stitcher.hpp"
#include "scroll_bounded_directory_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using Page = scroll_fixture::ExpandingDirectoryPage;

void compare(const Image& actual, const Image& expected, int offset, const char* action) {
    const std::string prefix = std::string("Wider fixed side ") + action + " at " + std::to_string(offset);
    if (actual.bounds() != expected.bounds()) throw std::runtime_error(prefix + " extent");
    for (int y = 0; y < actual.height(); ++y) {
        for (int x = 0; x < actual.width(); ++x) {
            if (actual.row(y)[x] != expected.row(y)[x])
                throw std::runtime_error(prefix + " differs at " + std::to_string(x) + "," + std::to_string(y));
        }
    }
}

void run(bool mirrored, ScrollAxis axis, bool prepend) {
    Page page{mirrored};
    const auto orient = [axis, prepend](Image image) {
        if (prepend) {
            std::ranges::reverse(image.pixels());
            image.flip_horizontal();
        }
        return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
    };
    ScrollStitcher stitch(axis);
    const auto shot = [&](int pos) {
        auto frame = orient(page.frame(pos));
        const auto bounds = frame.bounds();
        stitch.ingest_capture(std::move(frame), bounds);
        if (stitch.position() != (prepend ? -pos : pos))
            throw std::runtime_error("Wider fixed side did not align at " + std::to_string(pos));
    };
    const auto expected = [&](int pos) {
        auto image = page.expected(0, pos);
        if (prepend) {
            // The always-fixed button strip moves to the first screen.
            // The links that stopped later stay at their original page rows.
            const int width = Page::width - Page::outer, x = mirrored ? 0 : Page::outer;
            const auto head = page.frame(pos);
            for (int y = 0; y < pos; ++y) std::fill_n(image.row(y) + x, width, Page::paper);
            for (int y = 0; y < Page::height; ++y) std::copy_n(head.row(y) + x, width, image.row(pos + y) + x);
        }
        return orient(std::move(image));
    };
    for (int pos : Page::offsets) {
        shot(pos);
        if (pos >= 266) {
            compare(stitch.finish(), expected(pos), pos, "snapshot");
            compare(stitch.preview(Page::width, 2000).image, expected(pos), pos, "preview");
        }
    }
    if (!stitch.undo()) throw std::runtime_error("Wider fixed side cannot undo");
    compare(stitch.finish(), expected(510), 510, "undo");
    shot(Page::end);
    compare(stitch.take_output(), expected(Page::end), Page::end, "export");
}

void repeating_article(bool mirrored) {
    Page page{mirrored, true};
    constexpr int period = 64;
    for (int y = Page::sticky + period; y < page.text.height(); ++y)
        std::copy_n(page.text.row(y - period) + Page::inner, Page::outer - Page::inner, page.text.row(y) + Page::inner);
    ScrollStitcher stitch;
    // Three equal steps make the inner list look stationary. Only the
    // outer controls should be removed when the next step breaks the tie.
    for (int pos : {0, 69, 146, 210, 274, 338, 389, 464}) {
        stitch.ingest(page.frame(pos));
        if (pos >= Page::sticky) compare(stitch.finish(), page.expected(0, pos), pos, "repeating article");
    }
}
}

void verify_expanding_directory() {
    for (bool mirrored : {false, true}) repeating_article(mirrored);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (bool prepend : {false, true}) run(mirrored, axis, prepend);
}
