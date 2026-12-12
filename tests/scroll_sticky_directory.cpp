#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"
#include "scroll_bounded_directory_fixture.hpp"
#include "scroll_sticky_directory_fixture.hpp"
#include "scroll_foldback_directory_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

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

void verify_released_directories() {
    using namespace wsnip;
    const scroll_fixture::ReleasedDirectories page;
    for (bool separate : {false, true}) for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        ScrollStitcher stitch(axis);
        const auto crop = scroll_axes(page.selection, axis);
        const auto capture = [&](int position) {
            const auto step = stitch.ingest_capture(orient(page.frame(position)), crop);
            if (step == ScrollStep::LostOverlap || step == ScrollStep::Limit || stitch.position() != position - page.start)
                throw std::runtime_error("track the article as two directories unpin at " + std::to_string(position));
        };
        capture(page.start);
        capture(page.pinned);
        if (separate) capture(220);
        const auto pinned = stitch.finish();
        capture(page.crossing);
        if (!stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), pinned.pixels()))
            throw std::runtime_error("undo restores both sticky directories and their earlier coverage");
        capture(page.crossing);
        capture(0);
        const auto check = [&](int last) {
            const auto expected = orient(page.expected(0, last));
            const auto actual = stitch.finish();
            if (actual.bounds() != expected.bounds()) throw std::runtime_error("released directories changed output geometry");
            const auto diff = std::ranges::mismatch(actual.pixels(), expected.pixels());
            if (diff.in1 != actual.pixels().end()) {
                const auto index = diff.in1 - actual.pixels().begin();
                throw std::runtime_error("directory should occur once at its own row: " +
                    std::to_string(index % actual.width()) + "," + std::to_string(index / actual.width()));
            }
        };
        check(page.start);
        for (int offset : {page.crossing, 220, page.pinned, page.start, page.end}) capture(offset);
        check(page.end);
    }
    for (const int fault : {0, 1, 2, 3}) {
        ScrollStitcher stitch;
        stitch.ingest_capture(page.frame(page.start), page.selection);
        stitch.ingest_capture(page.frame(page.pinned), page.selection);
        const auto before = stitch.finish();
        auto bad = page.frame(page.crossing);
        if (fault == 0) bad.row(page.selection.top + 93)[page.columns / 2] ^= 1u;
        if (fault == 1) bad.row(page.selection.bottom + 16)[page.width / 2] ^= 1u;
        if (fault >= 2) {
            const int wrong = fault == 2 ? page.right_head + 20 : page.right_head - 244;
            for (int y = 0; y < page.height; ++y)
                std::copy_n(page.document.row(y + wrong) + page.width - page.columns,
                            page.columns, bad.row(y) + page.width - page.columns);
        }
        if (stitch.ingest_capture(bad, page.selection) != ScrollStep::LostOverlap ||
            stitch.position() != page.pinned - page.start || !std::ranges::equal(stitch.finish().pixels(), before.pixels()))
            throw std::runtime_error("an inconsistent or independently scrolling panel must not move the page: " +
                                     std::to_string(fault));
        if (stitch.ingest_capture(page.frame(page.crossing), page.selection) != ScrollStep::Extended ||
            stitch.ingest_capture(page.frame(0), page.selection) != ScrollStep::Extended ||
            !std::ranges::equal(stitch.finish().pixels(), page.expected(0, page.start).pixels()))
            throw std::runtime_error("a later clean view should recover both original directory positions");
    }
}

void verify_label_width() {
    using namespace wsnip;
    using namespace wsnip::scroll_detail;
    constexpr int w = 320, h = 480, known = 52, label = 78, margin = 96, footer = 432;
    constexpr Rect crop{0, 188, w, 292};
    const auto page = scroll_fixture::article(w, h + 126, 355);
    const auto view = [&](int position) {
        auto image = page.crop({0, position, w, position + h});
        for (int y = 0; y < h; ++y) {
            auto* row = image.row(y);
            std::fill_n(row, margin, 0xfffcfcfcu);
            if (y >= 120 && y < 134) std::fill(row + 15, row + label, 0xff202020u);
            if (y >= footer - 5)
                std::fill_n(row, w, y < footer - 1 ? 0xffedededu : y == footer - 1 ? 0xff777777u : 0xffdededeu);
            if (y >= footer + 12 && y < footer + 28) std::fill_n(row + 16, 188, 0xff242526u);
        }
        return image;
    };
    for (bool right : {false, true}) {
        auto old = view(0), next = view(126);
        if (right) { old.flip_horizontal(); next.flip_horizontal(); }
        const auto ignored = label_search_insets(old, next, crop);
        const auto extent = [&] {
            return stationary_label_extent(old, next, crop, ignored.top, h - ignored.bottom, known, right);
        };
        if (extent() != label) throw std::runtime_error("a fixed footer and its shadow cannot widen a sticky directory");
        const int x = right ? w - 1 - known : known;
        old.row(crop.top + 4)[x] = next.row(crop.top + 4)[x] = 0xff343434u;
        if (extent() != known) throw std::runtime_error("new directory columns must be blank throughout the selected strip");
    }
}

void verify_sticky_header(bool highlight) {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(highlight);
    const auto prior = page.frame(Page::before);
    const auto matched = page.frame(Page::crossing);
    const auto candidate = [&](const Image& pixels, Rect crop, std::optional<int> rejected = {}) {
        return scroll_detail::sticking_header_match(prior, pixels, crop, rejected);
    };
    const auto original = candidate(matched, matched.bounds());
    if (!original || original->displacement != Page::crossing - Page::before ||
        !original->panels[0] || !original->panels[1] || !original->panels[0]->tentative || !original->panels[1]->tentative)
        throw std::runtime_error("Leave the two directory boundaries provisional until both stop");
    const Rect crop{0, 50, Page::width, 270};
    const auto selected = candidate(matched, crop, Page::stop - Page::before);
    if (!selected || selected->incoming_top != Page::bar - crop.top ||
        candidate(matched, crop, 37) || candidate(matched, {0, 0, Page::width, Page::bar + 50}))
        throw std::runtime_error("Only override a cropped match following the same slower header with visible body evidence");
    if (highlight) {
        for (const Point point : {Point{21, 105}, Point{32, 105}, Point{28, 114}, Point{30, 114}}) {
            auto damaged = matched;
            damaged.row(point.y)[point.x] = 0xffee1111u;
            if (candidate(damaged, matched.bounds()))
                throw std::runtime_error("Reject a changed stripe, fill, letter or antialias color in the active link");
        }
    }
    for (const Point point : {Point{Page::width / 2, 33}, Point{7, 130}, Point{Page::right + 5, 401},
                              Point{Page::width / 2, 211}, Point{Page::left + 5, 308}}) {
        auto damaged = matched;
        damaged.row(point.y)[point.x] ^= 1u;
        if (candidate(damaged, matched.bounds()))
            throw std::runtime_error("A changed toolbar, article or directory must not establish the transition");
    }
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        const auto orient = [&](Image image) {
            if (right) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        ScrollStitcher stitch(axis);
        for (int offset : page.offsets) {
            const auto step = stitch.ingest(orient(page.frame(offset)));
            if ((offset && step != ScrollStep::Extended) || stitch.position() != offset)
                throw std::runtime_error("Track an article as its header and both directories stop together at " +
                                         std::to_string(offset));
        }
        auto check = [&](int offset) {
            const auto image = stitch.finish(), expected = orient(page.expected(0, offset));
            if (image.bounds() != expected.bounds()) throw std::runtime_error("Export the full document length");
            const auto diff = std::ranges::mismatch(image.pixels(), expected.pixels());
            if (diff.in1 != image.pixels().end()) {
                const auto first = diff.in1 - image.pixels().begin();
                throw std::runtime_error("Keep the toolbar and both directories at their original rows, mismatch at " +
                                         std::to_string(first % image.width()) + "," + std::to_string(first / image.width()));
            }
        };
        check(Page::end);
        if (!stitch.undo()) throw std::runtime_error("Undo the last step after the directories stopped");
        check(Page::crossing + 92);
        for (const auto selection : {crop, Rect{0, 320, Page::width, 540}}) {
            ScrollStitcher cropped(axis);
            for (int offset : page.offsets) {
                cropped.ingest_capture(orient(page.frame(offset)), scroll_axes(selection, axis));
                if (cropped.position() != offset) throw std::runtime_error("Follow the article in a short crop with a late toolbar");
            }
            auto expected = page.article.crop({0, selection.top, Page::width, selection.bottom + Page::end});
            for (int y = selection.height() + Page::stop; y < expected.height(); ++y) {
                std::fill_n(expected.row(y), Page::left, Page::paper);
                std::fill_n(expected.row(y) + Page::right, Page::width - Page::right, Page::paper);
            }
            const auto wanted = orient(std::move(expected)), actual = cropped.finish();
            const auto diff = std::ranges::mismatch(actual.pixels(), wanted.pixels());
            if (diff.in1 != actual.pixels().end() || actual.bounds() != wanted.bounds()) {
                const auto first = diff.in1 - actual.pixels().begin();
                throw std::runtime_error("Limit pinned directories to the selected strip, mismatch at " +
                    std::to_string(first % actual.width()) + "," + std::to_string(first / actual.width()) +
                    " from " + std::to_string(selection.top) + " active=" + std::to_string(highlight));
            }
        }
    }
}

void verify_initial_header_jump() {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(true);
    constexpr int first = Page::crossing + 60;
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        const auto orient = [&](Image image) {
            if (right) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        for (int fault = 0; fault < 6; ++fault) {
            ScrollStitcher stitch(axis);
            stitch.ingest(orient(page.frame(0)));
            auto middle = page.frame(first);
            if (fault == 1) middle.row(136)[Page::width / 2] ^= 1u;
            const auto jump = stitch.ingest(orient(std::move(middle)));
            if (jump != ScrollStep::LostOverlap || stitch.can_undo() || stitch.position() != 0)
                throw std::runtime_error("A single jump across the page header cannot confirm two sticky directories");
            auto frame = page.frame(Page::end);
            if (fault == 2) frame.row(5)[Page::width / 2] ^= 1u;
            if (fault == 3) frame.row(124)[Page::left + 25] ^= 1u;
            if (fault == 4) frame.row(205)[29] ^= 1u;
            if (fault == 5) {
                for (int y = 0; y < frame.height(); ++y)
                    std::copy_n(page.article.row(y + Page::end), Page::left, frame.row(y));
            }
            const auto step = stitch.ingest(orient(std::move(frame)));
            if (fault) {
                if (stitch.can_undo() || stitch.position() || !std::ranges::equal(stitch.finish().pixels(), orient(page.frame(0)).pixels()))
                    throw std::runtime_error("Disputed motion at either seam must keep the original viewport");
                continue;
            }
            const auto expected = orient(page.expected(0, Page::end));
            if (step != ScrollStep::Extended || stitch.position() != Page::end ||
                !std::ranges::equal(stitch.finish().pixels(), expected.pixels()) ||
                !std::ranges::equal(stitch.preview(Page::width, Page::height + Page::end).image.pixels(), expected.pixels()))
                throw std::runtime_error("Recover both verified movements after the initial page header jump");
            if (!stitch.undo() || stitch.position() != first || !stitch.undo() || stitch.can_undo() ||
                !std::ranges::equal(stitch.finish().pixels(), orient(page.frame(0)).pixels()))
                throw std::runtime_error("Undo both confirmed steps back to the initial viewport");
        }
        ScrollStitcher bounded(axis, Page::height + Page::end - 1);
        bounded.ingest(orient(page.frame(0)));
        bounded.ingest(orient(page.frame(first)));
        if (bounded.ingest(orient(page.frame(Page::end))) != ScrollStep::Limit || bounded.can_undo() ||
            bounded.position() || !std::ranges::equal(bounded.finish().pixels(), orient(page.frame(0)).pixels()))
            throw std::runtime_error("Reject an oversized two-step join before modifying either strip");

        // This nearby landing already passes the ordinary article match.
        // The partially moving directories need the same correction.
        ScrollStitcher direct(axis);
        for (int offset : {0, Page::crossing + 48, Page::end})
            direct.ingest(orient(page.frame(offset)));
        if (!std::ranges::equal(direct.finish().pixels(), orient(page.expected(0, Page::end)).pixels()))
            throw std::runtime_error("Recover the last visible rows of directly aligned initial directories");
    }
}

void verify_cropped_header_jump() {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(true);
    for (bool fast_end : {false, true})
    for (const auto crop : {Rect{0, 50, Page::width, 166}, Rect{0, 410, Page::width, 526}})
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool mirror : {false, true}) {
        const int jump = fast_end ? 126 : Page::crossing + 24;
        const int settled = fast_end ? 174 : Page::end - 52;
        const auto orient = [&](Image image) {
            if (mirror) image.flip_horizontal();
            return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
        };
        const auto expected = [&](int distance) {
            auto img = page.article.crop({0, crop.top, Page::width, crop.bottom + distance});
            for (int y = crop.height() + Page::stop; y < img.height(); ++y) {
                std::fill_n(img.row(y), Page::left, Page::paper);
                std::fill_n(img.row(y) + Page::right, Page::width - Page::right, Page::paper);
            }
            return orient(std::move(img));
        };
        for (int fault = 0; fault <= 5; ++fault) {
            ScrollStitcher stitch(axis, fault == 5 ? crop.height() + settled - 1 : 10000);
            const auto step = [&](int offset) {
                auto frame = page.frame(offset);
                if (offset == jump && fault == 1) frame.row(202)[155] ^= 1u;
                if (offset == settled && fault == 2) frame.row(15)[140] ^= 1u;
                if (offset == settled && fault == 3) frame.row(250)[133] ^= 1u;
                if (offset == settled && fault == 4) frame.row(180)[21] ^= 1u;
                return stitch.ingest_capture(orient(std::move(frame)), scroll_axes(crop, axis));
            };
            step(0);
            if (step(jump) != ScrollStep::LostOverlap || stitch.can_undo() || stitch.position())
                throw std::runtime_error("Wait for a stationary pair after jumping across a cropped header");
            const auto result = step(settled);
            if (fault) {
                if (stitch.can_undo() || stitch.position() || !std::ranges::equal(stitch.finish().pixels(), expected(0).pixels()) ||
                    (fault == 5 && result != ScrollStep::Limit))
                    throw std::runtime_error("Unexpected result at crop " + std::to_string(crop.top) +
                                             " with disputed or oversized sticky join " + std::to_string(fault));
                continue;
            }
            if (result != ScrollStep::Extended || stitch.position() != settled ||
                !std::ranges::equal(stitch.finish().pixels(), expected(settled).pixels()))
                throw std::runtime_error("Restore the article and both directories across two verified steps outside the crop");
            const auto last = expected(Page::end);
            if (step(Page::end) != ScrollStep::Extended || stitch.position() != Page::end ||
                !std::ranges::equal(stitch.finish().pixels(), last.pixels()) ||
                !std::ranges::equal(stitch.preview(crop.width(), crop.height() + Page::end).image.pixels(), last.pixels()) ||
                !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), expected(settled).pixels()))
                throw std::runtime_error("Continue past the stopped header, preview and undo the last fling");
            if (!stitch.undo() || stitch.can_undo() || !std::ranges::equal(stitch.finish().pixels(), expected(0).pixels()))
                throw std::runtime_error("Undo the confirmed pair back to the starting selection");
        }
    }
}

void verify_stopped_directories() {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(true);
    constexpr int dy = Page::end - Page::crossing;
    constexpr scroll_detail::PanelInsets sides{Page::left, Page::width - Page::right};
    const auto verify = [&](const Image& a, const Image& b) {
        const auto match = scroll_detail::stopped_header_match(a, b, sides);
        return match && match->displacement == dy && match->overlap_top == Page::bar;
    };
    auto old = page.frame(Page::crossing);
    const auto settled = page.frame(Page::end);
    auto rounded = settled;
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 4; ++x) {
        auto& pixel = rounded.row(280 + 3 * y)[10 + x];
        pixel = (pixel & 0xffffff00u) | (((pixel & 255u) + (x % 2 ? 1 : -1)) & 255u);
    }
    if (!verify(old, rounded)) throw std::runtime_error("Allow sparse, bidirectional rounding on a verified stationary side");
    auto edited = rounded;
    edited.row(281)[9] ^= 0x80;
    if (verify(old, edited)) throw std::runtime_error("Rounding never excuses a changed letter");
    Page::paint_link(rounded, 0, false);
    if (!verify(old, rounded)) throw std::runtime_error("Verify a cleared label separately from a rounding gradient");
    auto edge = settled;
    for (int i = 0; i < 16; ++i) {
        const int y = 96 + i * 13, x = 112 + i * 3;
        for (auto* row : {old.row(y + dy), edge.row(y)}) {
            row[x - 1] = 0xff222222u;
            row[x + 1] = 0xffccccccu;
            row[x] = 0xff555555u;
        }
        edge.row(y)[x] = i % 2 ? 0xff575757u : 0xff525252u;
    }
    if (!verify(old, edge)) throw std::runtime_error("Check each anti-aliased edge against its own unchanged neighbors");
    for (int fault = 0; fault < 3; ++fault) {
        auto next = edge;
        if (!fault) next.row(96)[112] = 0xff525752u;
        if (fault == 1) next.row(96)[113] ^= 1u;
        if (fault == 2) next.row(118)[153] ^= 1u;
        if (verify(old, next)) throw std::runtime_error("Reject changed edge hues, missing support or unrelated pixels " + std::to_string(fault));
    }
}

void verify_repeated_corners() {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(true);
    constexpr int dy = Page::end - Page::crossing;
    constexpr scroll_detail::PanelInsets sides{Page::left, Page::width - Page::right};
    auto a = page.frame(Page::crossing), b = page.frame(Page::end);
    const auto corner = [&](int x, int y, int sx, int sy, uint32_t old, uint32_t now, uint32_t ink) {
        for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) {
            const auto color = i >= 0 && j > 0 ? ink : 0xff181818u;
            a.row(y + dy + j * sy)[x + i * sx] = b.row(y + j * sy)[x + i * sx] = color;
        }
        a.row(y + dy)[x] = old;
        b.row(y)[x] = now;
    };
    for (int j = 0; j < 3; ++j) for (int x : {96, 176}) for (int sx : {-1, 1})
        corner(x + sx * 12, 120 + 44 * j, sx, 1, 0xff212121u, 0xff1c1c1cu, 0xff363636u);
    for (int sy : {-1, 1}) corner(217, 273 - sy * 2, -1, sy, 0xff181818u, 0xff1b1b1bu, 0xff646464u);
    const auto matched = [&](const Image& first, const Image& last) {
        return scroll_detail::stopped_header_match(first, last, sides, dy).has_value();
    };
    if (!matched(a, b)) throw std::runtime_error("Verify repeated and reflected antialias coverage on separate shapes");
    for (int test = 0; test < 4; ++test) {
        auto old = a, now = b;
        if (test == 0) now.row(271)[217] = old.row(271 + dy)[217];
        if (test == 1) now.row(120)[84] ^= 1u;
        if (test == 2) now.row(275)[215] = old.row(275 + dy)[215] = 0xff383838u;
        if (test == 3) for (int y : {271, 275}) now.row(y)[217] = 0xff1c181cu;
        if (matched(old, now)) throw std::runtime_error("Reject a missing, mismatched or recolored edge witness");
    }
}

void verify_stopped_fling() {
    using namespace wsnip;
    using Page = scroll_fixture::StickyHeaderPage;
    const Page page(true);
    constexpr Rect crop{0, 188, Page::width, 316};
    constexpr int prior = Page::crossing + 30;
    auto expected = page.article.crop({0, crop.top, Page::width, crop.bottom + Page::end});
    for (int y = crop.height() + Page::stop; y < expected.height(); ++y) {
        std::fill_n(expected.row(y), Page::left, Page::paper);
        std::fill_n(expected.row(y) + Page::right, Page::width - Page::right, Page::paper);
    }
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        for (bool damaged : {false, true}) {
            ScrollStitcher stitch(axis);
            for (int offset : {0, Page::before, Page::crossing, prior}) {
                stitch.ingest_capture(orient(page.frame(offset)), scroll_axes(crop, axis));
                if (stitch.position() != offset)
                    throw std::runtime_error("Establish stationary directories before a fling at " + std::to_string(offset));
            }
            auto final = page.frame(Page::end);
            for (int y = 0; y < 8; ++y) for (int x = 0; x < 4; ++x) {
                auto& pixel = final.row(251 + 3 * y)[10 + x];
                pixel = (pixel & 0xffffff00u) | (((pixel & 255u) + (x % 2 ? 1 : -1)) & 255u);
            }
            if (damaged) final.row(crop.top - 5)[Page::width / 2] ^= 1u;
            const auto before = stitch.finish();
            const auto step = stitch.ingest_capture(orient(std::move(final)), scroll_axes(crop, axis));
            if (damaged) {
                if (step != ScrollStep::LostOverlap || stitch.position() != prior ||
                    !std::ranges::equal(stitch.finish().pixels(), before.pixels()))
                    throw std::runtime_error("An unverified gap must not extend the cropped page");
            } else if (step != ScrollStep::Extended || stitch.position() != Page::end ||
                       !std::ranges::equal(stitch.finish().pixels(), orient(expected).pixels()) ||
                       !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), before.pixels())) {
                throw std::runtime_error("Bridge the cropped page from the original rows and undo it intact");
            }
        }
    }
}

void verify_sparse_pinned_fling() {
    using namespace wsnip;
    using namespace wsnip::scroll_detail;
    using Page = scroll_fixture::StickyHeaderPage;
    constexpr int w = Page::width * 2, h = Page::height;
    constexpr int left = Page::left * 2, right = Page::right * 2;
    constexpr int dy = Page::end - Page::crossing;
    constexpr Rect crop{0, 188, w, 316};
    const Page page(true);
    const auto wide = [&](int position, bool mirror, bool sparse) {
        const auto input = page.frame(position);
        Image result(w, h);
        for (int y = 0; y < h; ++y) {
            auto* row = result.row(y);
            for (int x = 0; x < w; ++x) row[x] = input.row(y)[x / 2];
            if (y < Page::bar) continue;
            std::fill_n(row + right - (right - left) / 3, (right - left) / 3, 0xff202020u);
            if (sparse) std::fill_n(row + left, (right - left) / 6 - 1, 0xff202020u);
        }
        if (mirror) result.flip_horizontal();
        return result;
    };
    for (bool mirror : {false, true}) {
        const auto old = wide(Page::crossing, mirror, false);
        const auto next = wide(Page::end, mirror, false);
        const PanelInsets sides = mirror ? PanelInsets{w - right, left} : PanelInsets{left, w - right};
        const auto recorded = [&](uint32_t background) {
            ScrollPanels history;
            const Frame original(old.crop(crop));
            ContextTravel travel{Page::crossing, sides, {}, {}};
            travel.background = {background, background};
            history.observe_context(original, original, {}, 0, Page::crossing, {}, travel, {});
            return history;
        };
        const auto history = recorded(Page::paper);
        const ContextView previous{old, crop, Page::crossing};
        const auto motion = measure_motion(old, next, crop);
        const auto move = history.pinned_fling(previous, next, motion);
        const auto expected = old.crop({0, crop.bottom, w, crop.top + dy});
        if (!move || move->dy != dy || !std::ranges::equal(move->gap.pixels(), expected.pixels()))
            throw std::runtime_error("Bridge a uniform code margin only from three independent moving groups");
        auto conflict = motion;
        conflict.dy = dy - 1;
        auto changed = next;
        changed.row(crop.top - 3)[mirror ? 180 : w - 180] ^= 1u;
        const auto few = wide(Page::crossing, mirror, true);
        if (history.pinned_fling(previous, next, conflict) || history.pinned_fling(previous, changed, motion))
            throw std::runtime_error("Reject conflicting motion or an edited margin");
        if (history.pinned_fling({old, crop, Page::crossing + 1}, next, motion) ||
            recorded(0xff123456u).pinned_fling(previous, next, motion))
            throw std::runtime_error("Reject an incomplete panel or a different background");
        if (history.pinned_fling({few, crop, Page::crossing}, wide(Page::end, mirror, true), motion))
            throw std::runtime_error("One moving group cannot make up for both margins");
    }
}

void verify_dense_labels() {
    using namespace wsnip;
    using namespace scroll_detail;
    using Page = scroll_fixture::FirstFlingDirectory;
    constexpr Rect area{0, Page::selected.top, Page::edge, Page::selected.bottom};
    static_assert(area.height() == 104);
    constexpr uint32_t ink = 0xff2f3236u, tint = 0xff727678u;
    for (int fault = 0; fault < 6; ++fault) {
        Image panel(Page::edge, Page::height, Page::background);
        const int x = fault == 3 ? 0 : 9;
        const int width = fault == 2 ? 10 : 2;
        for (int y = 0; y < 26; ++y) {
            std::fill_n(panel.row(area.top + 9 + y) + x, width, ink);
            std::fill_n(panel.row(area.top + 65 + y) + x, width, fault == 1 ? ink : tint);
        }
        if (fault == 4) panel.row(area.top + 36)[x] = ink;
        if (fault == 5) {
            for (int y = area.top; y < area.bottom; ++y) panel.row(y)[x + width] = 0xffbcbabbu;
        }
        const auto fill = panel_background(panel, area);
        if (visible_panel_background(panel, area, fill) != (fault == 0))
            throw std::runtime_error("Only isolated strokes with a unique, supported paper color may cover half the rows");
        if (!fault && !std::ranges::all_of(fill, [](auto color) { return color == Page::background; }))
            throw std::runtime_error("Ink on every other row must not cause a vertical streak");
    }
    Page page;
    for (int y = 0; y < 26; ++y) {
        std::fill_n(page.page.row(area.top + 9 + y) + 9, 2, ink);
        std::fill_n(page.page.row(area.top + 65 + y) + 9, 2, tint);
    }
    for (const auto axis : {ScrollAxis::Horizontal, ScrollAxis::Vertical}) for (bool right : {false, true}) {
        const auto orient = [&](Image image) {
            if (right) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        ScrollStitcher stitch(axis);
        for (const int offset : {0, Page::jump, Page::end})
            stitch.ingest_capture(orient(page.frame(offset, 0)), scroll_axes(Page::selected, axis));
        const auto actual = stitch.finish(), expected = orient(page.expected());
        if (stitch.position() != Page::end || expected.bounds() != actual.bounds() ||
            !std::ranges::equal(expected.pixels(), actual.pixels()))
            throw std::runtime_error("Do not repeat dense directory labels or carry their colors into the article");
    }
}

void verify_active_links() {
    using namespace wsnip;
    const scroll_fixture::HighlightDirectory page;
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        const auto orient = [&](Image pixels) {
            if (right) pixels.flip_horizontal();
            return axis == ScrollAxis::Vertical ? std::move(pixels) : transpose(pixels);
        };
        const auto box = scroll_axes(page.selected, axis);
        for (int fault : {0, 1, 2, 3, 4}) {
            ScrollStitcher stitch(axis);
            stitch.ingest_capture(orient(page.frame(0)), box);
            if (stitch.ingest_capture(orient(page.frame(page.jump)), box) != ScrollStep::Extended)
                throw std::runtime_error("confirm the stationary directory before the link changes");
            const auto prior = stitch.finish();
            auto next = page.frame(page.end);
            if (fault == 1) next.row(page.selected.top + 40)[22] ^= 1u;
            if (fault == 2) next.row(page.selected.top + 68)[31] = 0xffac0774u;
            if (fault == 3) next.row(page.selected.top + 34)[page.width / 2] ^= 1u;
            if (fault == 4) {
                const auto old = page.frame(0);
                for (int y = page.selected.top + 50; y < page.selected.bottom; ++y)
                    std::copy_n(old.row(y), page.edge, next.row(y));
            }
            const auto status = stitch.ingest_capture(orient(std::move(next)), box);
            if (fault) {
                if (status != ScrollStep::LostOverlap || !std::ranges::equal(prior.pixels(), stitch.finish().pixels()))
                    throw std::runtime_error("reject unpaired recoloring, unrelated marks and changes to the article");
                continue;
            }
            const auto expected = orient(page.expected());
            const auto actual = stitch.finish();
            if (status != ScrollStep::Extended || stitch.position() != page.end || actual.bounds() != expected.bounds() ||
                !std::ranges::equal(actual.pixels(), expected.pixels()))
                throw std::runtime_error("retain one original directory while its active link changes color and weight");
            if (!stitch.undo() || !std::ranges::equal(prior.pixels(), stitch.finish().pixels()))
                throw std::runtime_error("undo restores the previous article and active link");
        }
    }
}

void verify_initial_sidebar(int top) {
    using namespace wsnip;
    const scroll_fixture::FirstFlingDirectory page;
    constexpr int w = page.width, h = page.height, edge = page.edge, lag = page.lag, jump = page.jump, next = page.next;
    constexpr Rect band{0, 28, w, h - 28};
    const Rect selected{0, top, w, top + page.selected.height()};
    const auto shared_row = [&](int distance, bool reverse) {
        const int start = std::max(band.top, selected.top - distance);
        const int end = std::min(band.bottom - distance, selected.bottom);
        const int y = selected == page.selected ? (distance == jump ? 202 : 230) : (start + end) / 2;
        return y + (reverse ? distance : 0);
    };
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
            if (damage == 1) middle.row(shared_row(jump, reverse))[w / 2] ^= 1u;
            if (damage == 4) middle.row(selected.top + 5)[23] ^= 1u;
            feed(std::move(middle));
            if (stitch.can_undo()) throw std::runtime_error("wait for the partially scrolled sidebar to stop");
            auto last = page.frame(reverse ? 0 : jump + next, damage == 2 ? rail + 18 : rail);
            if (damage == 3) last.row(shared_row(next, reverse))[w / 2] ^= 1u;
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
            auto expected = page.page.crop({0, selected.top, w, selected.bottom + jump + next});
            // The fixture prints seven rows of ink every twenty-one rows.
            // Do not leave a partial directory label at the crop boundary.
            const int remainder = selected.bottom % 21;
            const int painted = selected.height() - (remainder < 7 ? remainder : 0);
            for (int y = painted; y < expected.height(); ++y)
                std::fill_n(expected.row(y), edge, page.background);
            if (!reverse) {
                const auto difference = std::mismatch(rows.pixels().begin(), rows.pixels().end(), expected.pixels().begin());
                if (difference.first != rows.pixels().end()) {
                    const auto offset = difference.first - rows.pixels().begin();
                    throw std::runtime_error("directory at " + std::to_string(top) + " differs at " +
                                             std::to_string(offset % w) + "," + std::to_string(offset / w));
                }
            }
            if (!stitch.undo() || stitch.can_undo()) throw std::runtime_error("undo the recovered jump as one action");
        }
    }
}

void verify_later_sidebar() {
    using namespace wsnip;
    const scroll_fixture::FirstFlingDirectory page;
    constexpr int w = page.width, h = page.height;
    constexpr int before = 34, distance = 130, remainder = 26, after = 78, total = before + distance + after;
    for (int top : {28, page.selected.top, h - 28 - page.selected.height()}) for (int sign : {1, -1}) for (bool moving : {false, true}) {
        const int start = sign > 0 ? 0 : total;
        const Rect selected{0, top, w, top + page.selected.height()};
        ScrollStitcher stitch;
        const auto feed = [&](int article, int rail) {
            return stitch.ingest_capture(page.frame(start + sign * article, start + sign * rail), selected);
        };
        if (feed(0, 0) != ScrollStep::Started || feed(before, before) != ScrollStep::Extended ||
            stitch.position() != sign * before)
            throw std::runtime_error("begin with a directory following the page");
        const auto early = stitch.finish();
        if (feed(before + distance, before + remainder) != ScrollStep::LostOverlap ||
            stitch.position() != sign * before)
            throw std::runtime_error("wait for the sidebar to finish sliding");
        const auto status = feed(total, before + remainder + (moving ? 16 : 0));
        if (moving) {
            if (status != ScrollStep::LostOverlap || stitch.position() != sign * before)
                throw std::runtime_error("an independently moving sidebar cannot supply missing rows");
            continue;
        }
        if (status != ScrollStep::Extended || stitch.position() != sign * total)
            throw std::runtime_error("reconnect after a sidebar stops part way through the capture");
        const auto output = stitch.finish();
        if (output.height() != total + selected.height()) throw std::runtime_error("include both steps after the pause");
        for (int y = 0; y < output.height(); ++y) {
            const auto* row = page.page.row(selected.top + y);
            if (!std::equal(row + page.edge, row + w, output.row(y) + page.edge))
                throw std::runtime_error("reconnecting the directory must not skip an article row");
        }
        if (!stitch.undo() || stitch.position() != sign * before) throw std::runtime_error("undo both steps together");
        const auto restored = stitch.finish();
        if (restored.bounds() != early.bounds() ||
            !std::equal(early.pixels().begin(), early.pixels().end(), restored.pixels().begin()))
            throw std::runtime_error("undo must also remove the later directory correction");
    }
}
} // namespace

void verify_sticky_directory() {
    using Fixture = scroll_fixture::FirstFlingDirectory;
    for (int top : {Fixture::selected.top, 28, Fixture::height - 28 - Fixture::selected.height()})
        verify_initial_sidebar(top);
    verify_later_sidebar();
    verify_sticky_header(false);
    verify_sticky_header(true);
    verify_initial_header_jump();
    verify_cropped_header_jump();
    verify_stopped_directories();
    verify_stopped_fling();
    verify_repeated_corners();
    verify_sparse_pinned_fling();
    verify_dense_labels();
    verify_active_links();
    verify_label_width();
    verify_released_directories();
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
