#include "core/scroll_stitcher.hpp"
#include "scroll_bounded_directory_fixture.hpp"
#include "scroll_sticky_directory_fixture.hpp"
#include "scroll_foldback_directory_fixture.hpp"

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

void verify_initial_sidebar() {
    using namespace wsnip;
    const scroll_fixture::FirstFlingDirectory page;
    constexpr int w = page.width, h = page.height, edge = page.edge, lag = page.lag, jump = page.jump, next = page.next;
    constexpr Rect selected = page.selected, band{0, 28, w, h - 28};
    for (bool right : {false, true}) for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [&](Image image) {
            if (right) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        for (bool reverse : {false, true}) for (int damage : {0, 1, 2, 3, 4}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](Image image) {
                return stitch.ingest_capture(orient(std::move(image)), scroll_axes(selected, axis), scroll_axes(band, axis));
            };
            const int start = reverse ? jump + next : 0, rail = reverse ? 0 : lag;
            feed(page.frame(start, reverse ? lag : 0));
            auto middle = page.frame(reverse ? next : jump, rail);
            if (damage == 1) middle.row(reverse ? 202 + jump : 202)[w / 2] ^= 1u;
            if (damage == 4) middle.row(selected.top + 5)[23] ^= 1u;
            feed(std::move(middle));
            if (stitch.can_undo()) throw std::runtime_error("wait for the partially scrolled sidebar to stop");
            auto last = page.frame(reverse ? 0 : jump + next, damage == 2 ? rail + 18 : rail);
            if (damage == 3) last.row(reverse ? 230 + next : 230)[w / 2] ^= 1u;
            feed(std::move(last));
            if (damage) {
                if (stitch.can_undo()) throw std::runtime_error("never fill an unverified gap across a moving sidebar");
                continue;
            }
            if (stitch.position() != (reverse ? -1 : 1) * (jump + next))
                throw std::runtime_error("reconnect the first jump after a slower sidebar stops moving");
            const auto output = stitch.finish();
            auto rows = axis == ScrollAxis::Horizontal ? transpose(output) : output;
            if (right) rows.flip_horizontal();
            if (rows.height() != selected.height() + jump + next) throw std::runtime_error("recover the entire article");
            for (int y = 0; y < rows.height(); ++y) {
                const auto* src = page.page.row(selected.top + y);
                if (!std::equal(src + edge, src + w, rows.row(y) + edge)) throw std::runtime_error("preserve each article pixel");
            }
            const auto expected = page.expected();
            if (!reverse && !std::equal(rows.pixels().begin(), rows.pixels().end(), expected.pixels().begin()))
                throw std::runtime_error("avoid repeating the directory");
            if (!stitch.undo() || stitch.can_undo()) throw std::runtime_error("undo the recovered jump as one action");
        }
    }
}
} // namespace

void verify_sticky_directory() {
    verify_initial_sidebar();
    verify_directory(false, 41);
    for (const int step : {15, 21, 28, 31, 33, 37, 39, 41, 44, 47, 53, 59, 63, 73, 84})
        verify_directory(true, step);
    verify_directory(true, 37, true);
}

void verify_foldback_directory() {
    using namespace wsnip;
    for (bool mirrored : {false, true}) {
        const scroll_fixture::FoldbackDirectoryPage page(mirrored);
        ScrollStitcher stitch;
        const auto capture = [&](int offset) {
            const auto step = stitch.ingest(page.frame(offset));
            if (step == ScrollStep::LostOverlap || step == ScrollStep::Limit || stitch.position() != offset - page.start)
                throw std::runtime_error("Track both directions through short overlaps around the directory");
        };
        const auto check = [&](int first, int last, int position, const char* message) {
            const auto expected = page.expected(first, last);
            const auto matches = [&](const Image& image) {
                return image.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), image.pixels().begin());
            };
            const auto preview = stitch.preview(expected.width(), expected.height());
            if (!matches(stitch.finish()) || !matches(preview.image) ||
                preview.viewport != Rect{0, position - first, page.width, position - first + page.height})
                throw std::runtime_error(message);
        };
        for (int offset : page.offsets) {
            if (offset == 0 && stitch.position() == 69 - page.start) {
                capture(offset);
                check(0, page.start, 0, "Use the leading viewport's directory in the preview before the foldback");
                if (!stitch.undo()) throw std::runtime_error("Undo the prepend to the top of the page");
                check(69, page.start, 69, "Undo restores the preceding directory and its highlight");
            }
            capture(offset);
        }
        check(0, page.end, page.end, "Retain the leading viewport's directory after reaching the far end of the page");
        if (!stitch.undo()) throw std::runtime_error("Undo the final append at the bottom of the page");
        check(0, 1186, 1186, "Undo at the far end preserves the leading viewport's directory");
        capture(page.end);
        check(0, page.end, page.end, "Recapture the last strip with every body and directory pixel intact");
    }
}

void verify_bounded_directory() {
    using namespace wsnip;
    for (bool card : {false, true}) for (bool mirrored : {false, true}) {
        const scroll_fixture::BoundedDirectoryPage page(card, mirrored);
        ScrollStitcher stitch;
        const auto capture = [&](int offset) {
            const auto step = stitch.ingest(page.frame(offset));
            if (step == ScrollStep::LostOverlap || step == ScrollStep::Limit || stitch.position() != offset - page.start)
                throw std::runtime_error("Track the article through both container boundaries");
        };
        const auto check = [&](int first, int last, const char* message) {
            const auto expected = page.expected(first, last);
            const auto matches = [&](const Image& image) {
                return image.bounds() == expected.bounds() && std::equal(expected.pixels().begin(), expected.pixels().end(), image.pixels().begin());
            };
            const int viewport_top = stitch.position() + page.start - first;
            const auto preview = stitch.preview(expected.width(), expected.height());
            if (!matches(stitch.finish()) || !matches(preview.image) ||
                preview.viewport != Rect{0, viewport_top, page.width, viewport_top + page.height})
                throw std::runtime_error(message);
        };
        for (int offset : page.offsets) {
            capture(offset);
            if (offset != 0) continue;
            check(0, page.start, "Keep header text and both directories in their document positions");
            if (!stitch.undo()) throw std::runtime_error("Undo the prepend to the top of the shared-background page");
            check(21, page.start, "Undo at the top preserves the discovered start of the bounded directory");
            capture(0);
        }
        check(0, page.end, "Keep footer text and any verified bottom card after folding back");
        if (!stitch.undo()) throw std::runtime_error("Undo the append at the bottom of the shared-background page");
        check(0, 1040, "Undo at the bottom restores the previous card and viewport");
        capture(page.end);
        check(0, page.end, "Recapture the footer with every preview and export pixel intact");
    }
}
