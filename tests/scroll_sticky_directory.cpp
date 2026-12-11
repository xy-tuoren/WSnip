#include "core/scroll_stitcher.hpp"
#include "scroll_sticky_directory_fixture.hpp"

#include <stdexcept>

void verify_sticky_directory() {
    using namespace wsnip;
    const scroll_fixture::StickyDirectoryPage page;
    const int end = page.length - page.height;
    for (bool mirrored : {false, true}) {
        const auto view = [&](int offset) {
            auto image = page.frame(offset);
            if (mirrored) image.flip_horizontal();
            return image;
        };
        ScrollStitcher stitch;
        stitch.ingest(view(0));
        for (int offset = 41; offset < end; offset += 41) {
            if (stitch.ingest(view(offset)) != ScrollStep::Extended || stitch.position() != offset)
                throw std::runtime_error("Track the article as its second sidebar sticks");
        }
        stitch.ingest(view(end));
        if (!stitch.undo() || stitch.ingest(view(end)) != ScrollStep::Extended)
            throw std::runtime_error("Undo and reappend a strip after the sidebar sticks");
        auto expected = page.expected();
        if (mirrored) expected.flip_horizontal();
        const auto matches = [&](const Image& image) {
            return image.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), image.pixels().begin());
        };
        if (!matches(stitch.finish()) || !matches(stitch.preview(page.width, page.length).image))
            throw std::runtime_error("Keep the complete directory at its original document position in preview and export");
    }
}
