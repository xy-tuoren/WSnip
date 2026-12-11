#include "core/scroll_stitcher.hpp"
#include "scroll_sticky_directory_fixture.hpp"

#include <stdexcept>

namespace {
void verify_directory(bool button, int step, bool document_badge = false) {
    using namespace wsnip;
    scroll_fixture::StickyDirectoryPage page(button);
    if (document_badge) {
        for (int y = 58; y < 83; ++y) std::fill_n(page.menu.row(y) + page.right + 22, 30, 0xff403c3cu);
    }
    const int end = page.length - page.height;
    for (bool mirrored : {false, true}) {
        const auto view = [&](int offset) {
            auto image = page.frame(offset);
            if (mirrored) image.flip_horizontal();
            return image;
        };
        ScrollStitcher stitch;
        stitch.ingest(view(0));
        for (int offset = step; offset < end; offset += step) {
            if (stitch.ingest(view(offset)) != ScrollStep::Extended || stitch.position() != offset)
                throw std::runtime_error("Track the article as its second sidebar sticks");
        }
        stitch.ingest(view(end));
        if (!stitch.undo() || stitch.ingest(view(end)) != ScrollStep::Extended)
            throw std::runtime_error("Undo and reappend a strip after the sidebar sticks");
        auto expected = page.expected(step);
        if (mirrored) expected.flip_horizontal();
        const auto matches = [&](const Image& image) {
            return image.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), image.pixels().begin());
        };
        if (!matches(stitch.finish()) || !matches(stitch.preview(page.width, page.length).image))
            throw std::runtime_error("Keep the complete directory at its original document position in preview and export");
    }
}
} // namespace

void verify_sticky_directory() {
    verify_directory(false, 41);
    for (const int step : {15, 21, 28, 31, 33, 37, 39, 41, 44, 47, 53, 59, 63, 73, 84})
        verify_directory(true, step);
    verify_directory(true, 37, true);
}
