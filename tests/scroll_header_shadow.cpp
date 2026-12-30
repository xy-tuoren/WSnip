#include "core/scroll_stitcher.hpp"
#include "scroll_shadow_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using namespace wsnip::scroll_detail;
using Page = scroll_fixture::ShadowPage;

void check(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

void compare(const Image& actual, const Image& expected, int position) {
    if (actual.bounds() != expected.bounds())
        throw std::runtime_error("Article at " + std::to_string(position) + " is " + std::to_string(actual.width()) +
                                 "x" + std::to_string(actual.height()) + ", expected " +
                                 std::to_string(expected.width()) + "x" + std::to_string(expected.height()));
    if (!std::ranges::equal(actual.pixels(), expected.pixels()))
        throw std::runtime_error("A header, menu or article pixel changed at position " + std::to_string(position));
}

void follow(ScrollAxis axis, bool left, bool reverse) {
    const Page page{left, !reverse};
    const int origin = reverse ? 240 : 0;
    const auto selected = scroll_axes(page.crop, axis);
    const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    ScrollStitcher stitch(axis);
    int first = origin, last = origin;
    const auto send = [&](int offset) {
        auto image = orient(page.frame(offset));
        check(!stitch.mixed_scroll_positions(image, selected), "the completed menu transition is a coherent view");
        stitch.observe_capture(std::move(image), selected, true);
        // One frame cannot say whether the directory has stopped yet.
        const int confirmed = page.expects_pause(offset) ? page.before : offset;
        if (stitch.position() != confirmed - origin)
            throw std::runtime_error("Shadowed article at " + std::to_string(offset) + " from " +
                                     std::to_string(origin) + " stopped at " + std::to_string(stitch.position() + origin));
        first = std::min(first, confirmed);
        last = std::max(last, confirmed);
        compare(stitch.finish(), orient(page.expected(first, last)), offset);
    };
    if (reverse) for (int pos : {240, 160}) send(pos);
    for (int pos : page.offsets) send(pos);
    const auto result = orient(page.expected(0, page.end));
    compare(stitch.preview(900, 900).image, result, page.end);
    check(stitch.undo(), "undo the last unobstructed view");
    last = 320;
    send(page.end);
    check(stitch.undo() && stitch.undo(), "undo the two steps that released the menu");
    compare(stitch.finish(), orient(page.expected(0, 240)), 240);
    last = 240;
    for (int pos : {320, 400}) send(pos);
    compare(stitch.take_output(), result, page.end);
}

void centered(ScrollAxis axis, bool left, bool reverse) {
    const scroll_fixture::CenteredArticle page{{left}};
    const auto selected = scroll_axes(page.crop, axis);
    const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    const int origin = reverse ? page.end : 0;
    const int dest = page.end - origin;
    const auto expected = orient(page.expected(0, page.end));
    ScrollStitcher stitch(axis);
    stitch.observe_capture(orient(page.frame(origin)), selected, true);
    for (int offset : {dest, origin, dest}) {
        stitch.observe_capture(orient(page.frame(offset)), selected, true);
        check(stitch.position() == offset - origin, "centered selection crossed the shadow and footer");
        compare(stitch.finish(), expected, offset);
    }
    compare(stitch.preview(900, 900).image, expected, dest);
    check(stitch.undo(), "a fast step can be removed");
    compare(stitch.finish(), orient(page.frame(origin).crop(page.crop)), origin);
    stitch.observe_capture(orient(page.frame(dest)), selected, true);
    compare(stitch.take_output(), expected, dest);
}

void centered_directory() {
    const scroll_fixture::CenteredArticle page{{false}};
    const auto crop = page.crop;
    const int shift = Page::sticky, x = Page::text + 10;
    auto upper = page.frame(0);
    for (int y = Page::header + 16; y < Page::footer; ++y)
        std::copy_n(page.source.directory.row(y), Page::menu, upper.row(y) + Page::text);
    ContextSample prior{page.frame(page.end), crop};
    const auto travel = [&] {
        return shadowed_window_travel(prior.view(), upper, -page.end, {0, Page::menu}, true, nullptr);
    };
    // Two separated underline ends shift in color by one level. All
    // the surrounding paper and the rest of each stroke are unchanged.
    for (int y : {crop.top + 16, crop.bottom - 8}) {
        for (auto* row : {upper.row(y + shift), prior.image.row(y)}) {
            row[x - 1] = Page::paper;
            row[x] = 0xffa7a7a7;
            std::fill_n(row + x + 1, 14, Page::ink);
        }
        upper.row(y + shift)[x] += 0x010101;
    }
    const auto movement = travel();
    check(movement && movement->directory_heads[1] == shift - page.end &&
          movement->directory_start == shift - page.end + crop.height(),
          "keep the first copy of the directory across minor underline rounding");
    const auto change = [&](int column, int y, uint32_t mask) {
        upper.row(y)[column] ^= mask;
        const bool accepted = travel().has_value();
        upper.row(y)[column] ^= mask;
        return accepted;
    };
    const int edge = crop.top + 16 + shift;
    check(!change(x, edge, 0x80), "high contrast changes are not rounding");
    check(!change(x, edge, 0x01000000), "a change in alpha is not rounding");
    check(!change(x + 3, edge, 1), "a rounded endpoint needs a shared solid stroke");
    check(!change(x + 24, edge, 1), "scattered changes cannot qualify as underline edges");
    check(!change(110, crop.top + page.end + 2, 1), "a disputed article pixel blocks the entire step");
}

using Fling = scroll_fixture::FlingPage;

void follow_fling(ScrollAxis axis, bool left, Rect crop) {
    const Fling page{left, crop};
    const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    const auto selected = scroll_axes(crop, axis);
    ScrollStitcher stitch(axis);
    for (int pos : page.offsets) {
        const auto step = stitch.observe_capture(orient(page.frame(pos)), selected, true);
        if (page.expects_pause(pos)) {
            check(step == ScrollStep::LostOverlap, "wait for the menu to stop before writing");
            stitch.observe_capture(orient(page.frame(pos)), selected, true);
            check(!stitch.can_undo(), "repeat reads of the moving directory do not confirm the step");
        }
        const int confirmed = page.expects_pause(pos) ? 0 : pos;
        check(stitch.position() == confirmed, "the article must not follow the overshooting menu");
        compare(stitch.finish(), orient(page.expected(0, confirmed)), pos);
    }
    compare(stitch.preview(2048, 2048).image, orient(page.expected(0, page.end)), page.end);
    for (int pos : {page.last, page.settled, page.start}) {
        check(stitch.undo(), "undo through the first fast scroll");
        compare(stitch.finish(), orient(page.expected(0, pos)), pos);
    }
    check(!stitch.can_undo(), "the two provisional images are not separate canvas edits");
    // After returning the source to its original position, the old
    // footer and a fresh sequence must agree again.
    for (int pos : page.offsets) stitch.observe_capture(orient(page.frame(pos)), selected, true);
    compare(stitch.take_output(), orient(page.expected(0, page.end)), page.end);
}

void partial_fling() {
    const Fling page{false, Fling::bottom};
    for (int target : {page.second, page.settled}) for (bool columns : {true, false}) {
        ScrollStitcher stitch;
        int previous = 0;
        for (int pos : page.offsets) {
            if (pos == target) {
                auto partial = page.frame(pos);
                const auto prior = page.frame(previous);
                const int rows = columns ? page.height : page.height / 2;
                const int cols = columns ? page.width / 2 : page.width;
                for (int y = 0; y < rows; ++y) std::copy_n(prior.row(y), cols, partial.row(y));
                for (int retry = 0; retry < 2; ++retry)
                    stitch.observe_capture(partial, page.crop, true);
                check(stitch.position() == 0 && !stitch.can_undo(), "do not commit a half-painted sidebar");
            }
            stitch.observe_capture(page.frame(pos), page.crop, true);
            const int confirmed = page.expects_pause(pos) ? 0 : pos;
            check(stitch.position() == confirmed, "resume a provisional sidebar after the complete repaint");
            compare(stitch.finish(), page.expected(0, confirmed), pos);
            previous = pos;
        }
    }
}

void repaint_above_footer(ScrollAxis axis, bool left, bool unchanged_crop) {
    const Fling page{left, Fling::bottom};
    const auto orient = [axis](Image image) {
        return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
    };
    const auto selection = scroll_axes(page.crop, axis);
    ScrollStitcher stitch(axis);
    for (const int pos : page.offsets) {
        if (pos == page.end) break;
        stitch.observe_capture(orient(page.frame(pos)), selection, true);
    }
    const auto check_previous = [&] {
        check(stitch.position() == page.last, "Keep the verified position through a split repaint");
        compare(stitch.finish(), orient(page.expected(0, page.last)), page.last);
    };
    check_previous();
    check(stitch.begin_edge_push(ScrollEdge::End), "Start a wheel step at the last confirmed edge");
    auto partial = page.frame(page.end);
    const auto prior = page.frame(page.last);
    const int first = unchanged_crop ? page.height / 2 : 0;
    std::copy_n(prior.row(first), page.width * (page.height / 2), partial.row(first));
    for (int i = 0; i < 2; ++i) {
        stitch.observe_capture(orient(partial), selection, true);
        check_previous();
    }
    // A mismatch in a shared article row must still prevent the jump.
    auto disputed = page.frame(page.end);
    disputed.row(136)[page.width / 2] ^= 0x00000080u;
    stitch.observe_capture(orient(std::move(disputed)), selection, true);
    check_previous();
    stitch.observe_capture(orient(page.frame(page.end)), selection, true);
    check(stitch.position() == page.end, "Recover a large sidebar step after the footer crop repaints");
    compare(stitch.finish(), orient(page.expected(0, page.end)), page.end);
    check(stitch.undo(), "The recovered sidebar step is one edit");
    check_previous();
    check(stitch.undo() && stitch.position() == page.settled, "A torn image must not add another undo entry");
}

void disputed_fling() {
    const Fling page{false, scroll_fixture::CenteredArticle::crop};
    const auto before = page.frame(0).crop(page.crop);
    auto stationary = page.frame(0), blinking = page.frame(page.first);
    for (Image* view : {&stationary, &blinking})
        for (int y = page.crop.top; y < page.crop.bottom; ++y)
            std::fill_n(view->row(y), page.text, Page::paper);
    for (int y = page.crop.top + 20; y < page.crop.top + 42; ++y) blinking.row(y)[48] = Page::ink;
    check(!sidebar_motion(stationary, blinking, page.crop),
          "motion outside the crop and a blinking caret cannot establish an article step");
    auto initial = page.frame(0), after = page.frame(page.first);
    std::fill_n(initial.row(page.footer), page.menu, Page::paper);
    std::fill_n(after.row(page.footer), page.menu, Page::paper);
    check(!sidebar_motion(initial, after, page.crop),
          "a stationary card along one side cannot establish a full-width banner");
    for (int bad : {page.first, page.second, page.settled, -1, -2}) {
        ScrollStitcher stitch;
        for (int pos : {0, page.first, page.second, page.settled}) {
            auto view = page.frame(pos);
            if (pos == bad) view.row(124)[172] ^= 1;
            if (bad == -1 && pos >= page.second) view.row(194)[page.text + 90] ^= 1;
            if (bad == -2 && pos == page.settled)
                for (int y = page.header + 16; y < page.footer; ++y)
                    std::copy_n(page.directory.row(y + 80), page.menu, view.row(y) + page.text);
            stitch.ingest_capture(std::move(view), page.crop);
        }
        check(stitch.position() == 0 && !stitch.can_undo(), "reject a disputed gap or a menu still scrolling");
        compare(stitch.finish(), before, bad);
    }
    for (const auto crop : {page.crop, page.whole, page.bottom}) {
        const int length = crop.height() + page.settled;
        for (bool pixels : {false, true}) {
            const int rows = pixels ? length : length - 1;
            const int budget = pixels ? page.width * length - 1 : page.width * length;
            ScrollStitcher limited(ScrollAxis::Vertical, rows, budget);
            for (int pos : {0, page.first, page.second}) limited.ingest_capture(page.frame(pos), crop);
            check(limited.ingest_capture(page.frame(page.settled), crop) == ScrollStep::Limit,
                  "check the total extension before allocating or moving the footer");
            compare(limited.finish(), page.frame(0).crop(crop), 0);
        }
    }
}

void changed_after_undo() {
    const Page page{false, true};
    for (const Point edit : {Point{114, 148}, Point{409, 109}, Point{27, 521}}) {
        ScrollStitcher stitch;
        for (int pos : page.offsets) stitch.ingest_capture(page.frame(pos), page.crop);
        check(stitch.position() == page.end && stitch.undo() && stitch.undo(), "restore the earlier fixed directory");
        auto changed = page.frame(320);
        changed.row(edit.y)[edit.x] ^= 1;
        stitch.ingest_capture(std::move(changed), page.crop);
        check(stitch.position() == 240, "a different article, menu or outer row cannot restore the removed step");
        compare(stitch.finish(), page.expected(0, 240), 240);
    }
}

void require_independent_views() {
    const Page page{false};
    const auto crop = page.crop;
    const ContextSample anchor{page.frame(0), crop};
    auto settled = page.frame(160);
    const auto pending = page.frame(112).crop(crop);
    const auto join = [&](const Image* prior) {
        return shadowed_window_travel(anchor.view(), settled, 160, {}, true, prior);
    };
    const auto confirmed = join(&pending);
    check(confirmed && confirmed->header.travel == page.sticky && confirmed->header.original_rows == page.sticky,
          "preserve every line of the directory on its way to the toolbar");
    check(!join(nullptr), "a menu scrolling at a different speed needs a second observation");
    auto changed = pending;
    changed.row(32)[page.text + 8] ^= 1;
    check(!join(&changed), "a moving panel cannot qualify as a settled directory");
    const auto duplicate = settled.crop(crop);
    check(!join(&duplicate), "identical desktop reads are not independent evidence of travel");
    settled.row(280)[100] ^= 1;
    check(!join(&pending), "a disputed article row cannot be used to bridge a gap");
    settled = page.frame(160);
    for (int y = page.header; y < page.header + 16; ++y)
        std::fill_n(settled.row(y), page.text, 0xffaaaaaau);
    check(!join(&pending), "a solid overlay does not confirm a header shadow");

    ScrollStitcher limited(ScrollAxis::Vertical, crop.height() + 159);
    for (int pos : {0, 112}) limited.ingest_capture(page.frame(pos), crop);
    check(limited.ingest_capture(page.frame(160), crop) == ScrollStep::Limit,
          "recovering across the pending selection respects the output budget");
    compare(limited.finish(), page.frame(0).crop(crop), 0);
}

void dark_article() {
    constexpr int width = Page::width, height = Page::height, step = 96;
    const auto crop = Page::crop;
    auto paper = Page::make_article();
    for (auto& pixel : paper.pixels()) pixel = pixel == Page::paper ? 0xff092844 : (pixel ^ 0x00808080u);
    const auto frame = [&](int pos) {
        auto image = paper.crop({0, pos, width, height + pos});
        for (int y = 0; y < Page::header; ++y) {
            auto* row = image.row(y);
            std::fill_n(row, width, 0xffeeeeeeu);
            if (y >= 10 && y < 40) for (int x = 10; x < 120; x += 6) row[x] = Page::ink;
        }
        // Compositing over a dark background can lighten a channel.
        for (int y = Page::header; y < Page::header + 10; ++y)
            for (int x = 0; x < width; ++x) image.row(y)[x] += 1;
        return image;
    };
    const ContextSample prior{frame(0), crop};
    auto after = frame(step);
    const auto travel = [&] { return shadowed_window_travel(prior.view(), after, step, {}, true, nullptr); };
    check(travel().has_value(), "shared title strokes and a common edge identify a faint shadow over dark paper");
    ScrollStitcher stitch;
    stitch.observe_capture(prior.image, crop, true);
    stitch.observe_capture(after, crop, true);
    auto expected = paper.crop({0, crop.top, width, crop.bottom + step});
    std::copy_n(prior.image.row(crop.top), width * crop.height(), expected.row(0));
    compare(stitch.finish(), expected, step);
    after.row(Page::header + 7)[100] ^= 0x00800000u;
    check(!travel(), "a changed graphic is not a slight shadow over dark paper");
    after = frame(step);
    for (int y = 0; y < crop.top; ++y) std::fill_n(after.row(y), width, 0xffeeeeeeu);
    check(!travel(), "a horizontal rule without fixed title text must not hide the changed rows");
}
} // namespace

void verify_header_shadow() {
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool left : {false, true}) for (bool reverse : {false, true}) {
            follow(axis, left, reverse);
            centered(axis, left, reverse);
        }
    require_independent_views();
    centered_directory();
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool left : {false, true})
            for (auto crop : {Fling::whole, Page::crop, scroll_fixture::CenteredArticle::crop, Fling::bottom})
                follow_fling(axis, left, crop);
    partial_fling();
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool left : {false, true}) for (bool unchanged_crop : {false, true})
            repaint_above_footer(axis, left, unchanged_crop);
    disputed_fling();
    changed_after_undo();
    dark_article();
}
