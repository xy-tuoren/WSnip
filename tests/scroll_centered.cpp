#include "core/scroll_stitcher.hpp"
#include "scroll_centered_fixture.hpp"
#include "scroll_edge_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace wsnip;
using namespace wsnip::scroll_detail;
using Page = scroll_fixture::CenteredMenus;

void check(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

bool same(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && std::ranges::equal(a.pixels(), b.pixels());
}

void centered_join(int step) {
    constexpr int width = 336, height = 540;
    constexpr Rect crop{0, 220, width, 320};
    const auto page = scroll_fixture::test_texture(width, height + step);
    auto first = page.crop({0, 0, width, height});
    auto last = page.crop({0, step, width, height + step});
    // The upper view supplies the first selected rows, the lower view
    // supplies the last. Their redundant copies outside the crop differ.
    last.row(crop.top + 4 - step)[91] ^= 1;
    first.row(crop.bottom - 6 + step)[231] ^= 0x00002000u;
    const auto expected = page.crop({0, crop.top, width, crop.bottom + step});
    const auto motion = measure_motion(first, last, crop);
    const auto verified = rasterized_margin_travel({first, crop}, last, motion);
    check(verified && verified->dy == step, "confirm an intact join between two changing margins");
    for (bool down : {false, true}) for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](const Image& image) {
            return axis == ScrollAxis::Vertical ? image : transpose(image);
        };
        const auto selected = scroll_axes(crop, axis);
        const auto& a = down ? first : last;
        const auto& b = down ? last : first;
        ScrollStitcher stitch(axis);
        stitch.ingest_capture(orient(a), selected);
        check(stitch.ingest_capture(orient(b), selected) == ScrollStep::Extended &&
              stitch.position() == (down ? step : -step) && same(stitch.finish(), orient(expected)),
              "do not use the obscured context in either direction");
        check(stitch.undo() && same(stitch.finish(), orient(a.crop(crop))), "undo the entire centered join");
        check(stitch.ingest_capture(orient(b), selected) == ScrollStep::Extended &&
              same(stitch.finish(), orient(expected)), "recheck the join after undoing the first step");
    }
    for (const int x : {0, width / 2, width - 1}) {
        auto changed = last;
        changed.row((crop.bottom + crop.top - step) / 2)[x] ^= 0x20u;
        check(!rasterized_margin_travel({first, crop}, changed, motion),
              "one changed pixel in a shared crop or a gap vetoes the join");
    }
    for (int y = 0; y < height; ++y) {
        for (auto* frame : {&first, &last}) {
            std::fill_n(frame->row(y), width / 4, Page::paper);
            std::fill_n(frame->row(y) + width * 3 / 4, width / 4, Page::paper);
        }
    }
    check(!rasterized_margin_travel({first, crop}, last, motion),
          "a moving demonstration alone cannot move the centered page");
}

void menu_background() {
    Page page;
    const ContextSample before{page.frame(0), page.crop};
    auto after = page.frame(31);
    const ContextRows next{after};
    ScrollPanels::BoundaryRows rows{};
    rows.prior = &before;
    rows.next = &next;
    const int x = page.width - page.side;
    const auto picture = before.image.crop({x, page.crop.top, page.width, page.crop.bottom});
    const auto colors = panel_background(picture, picture.bounds());
    check(!visible_panel_background(picture, picture.bounds(), colors), "the picture dominates the short selection");
    check(rows.exposed_paper(x, page.side) == page.paper, "read the flat margin beyond the picture");

    // Ordinary short wheel steps can identify the menu before any
    // context jump. Every row below its original copy must be paper.
    ScrollPanels panels;
    const PanelGaps gaps{std::nullopt, PanelGap{x, x}};
    const auto body = [&](int offset) { return Rect{0, 0, page.width, page.crop.height() + offset}; };
    const Frame first(before.image.crop(page.crop)), second(after.crop(page.crop)), third(page.frame(58).crop(page.crop));
    panels.observe(first, second, {}, gaps, 0, 31, body(0), body(31), {}, rows);
    const ContextSample settled{after, page.crop, 31};
    const auto last = page.frame(58);
    const ContextRows current{last};
    rows.prior = &settled;
    rows.next = &current;
    panels.observe(second, third, {}, gaps, 31, 58, body(31), body(58), {}, rows);
    for (int y = 0; y < body(58).bottom; ++y) {
        const auto panel = panels.rows(y, 0)[1];
        check(panel.x == x && panel.width() == static_cast<size_t>(page.side), "keep the full picture column");
        for (int i = 0; i < page.side; ++i)
            check(panel[i] == (y < picture.height() ? picture.row(y)[i] : page.paper),
                  "the picture must never turn into vertical color stripes");
    }
    rows.prior = &before;
    rows.next = &next;
    after.row(page.crop.bottom + 19)[x + 25] ^= 1u;
    check(!rows.exposed_paper(x, page.side), "the entire menu must be stationary even outside the selection");
    rows.prior = nullptr;
    check(!rows.exposed_paper(x, page.side), "a missing context cannot identify the paper under a picture");
}

void moving_paper(bool mirrored, int period, ScrollAxis axis) {
    Page page{mirrored, period};
    ScrollStitcher stitch(axis);
    const auto orient = [axis](Image image) {
        return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
    };
    const auto compare = [&](int offset) {
        const auto expected = orient(page.expected(0, offset));
        check(stitch.position() == offset && same(stitch.finish(), expected),
              "keep a single picture, its real background and every article row");
        check(same(stitch.preview(page.width, page.crop.height() + offset).image, expected),
              "centered menu preview must agree with the export");
    };
    const auto add = [&](int offset) {
        const auto status = stitch.ingest_capture(orient(page.frame(offset)), scroll_axes(page.crop, axis));
        if (status != (offset == 0 ? ScrollStep::Started : ScrollStep::Extended))
            throw std::runtime_error("Centered menus stopped at " + std::to_string(stitch.position()) +
                ", expected " + std::to_string(offset) + ", period " + std::to_string(period) +
                (mirrored ? ", mirrored" : "") + (axis == ScrollAxis::Horizontal ? ", horizontal" : ""));
        compare(offset);
    };
    for (const int offset : page.offsets) {
        if (offset == page.offsets[1]) {
            add(offset - 11);
            check(stitch.undo(), "return to the initial fixed menus");
            compare(0);
        }
        add(offset);
    }
    check(stitch.undo(), "undo the last shaded interval");
    compare(page.offsets[page.offsets.size() - 2]);
    add(page.end - 14);
    add(page.end);
    check(same(stitch.take_output(), orient(page.expected(0, page.end))), "consume the final centered document");
    ScrollStitcher restored(axis);
    for (const int offset : page.offsets) {
        if (offset == page.end) check(restored.undo() && restored.position() == page.settled, "undo at the gradient");
        restored.ingest_capture(orient(page.frame(offset)), scroll_axes(page.crop, axis));
    }
    check(same(restored.take_output(), orient(page.expected(0, page.end))), "bridge the gap across an undone interval");
}

void conflicting_menus() {
    const Page page;
    const int first = page.offsets[1];
    const auto initial = page.frame(0), next = page.frame(first);
    const auto motion = measure_motion(initial, next, page.crop);
    ScrollPanels panels;
    const auto accepted = panels.between_directories({initial, page.crop}, next, motion, {});
    check(accepted && accepted->panels.left == page.side && accepted->panels.right == page.side &&
          accepted->background[1] == page.paper, "measure both menus and the exposed paper");
    for (int fault : {0, 1, 2, 3, 4}) {
        auto b = next;
        auto evidence = motion;
        if (fault == 0) b.row(page.crop.top - 8)[page.width / 2] ^= 1u;
        if (fault == 1) b.row(155)[18] ^= 1u;
        if (fault == 2) evidence.spans_overlap = false;
        if (fault == 3) evidence.touches_selection = false;
        if (fault == 4) evidence.dy = -first;
        check(!panels.between_directories({initial, page.crop}, b, evidence, {}),
              "a conflicting article, menu or displacement cannot establish the two margins");
    }
    panels.observe_context(Frame(initial.crop(page.crop)), Frame(next.crop(page.crop)), {}, 0, first, {}, *accepted, {});
    const int distance = 281 - first;
    const auto shifted = page.frame(first + distance);
    const auto accepted_gradient = panels.moving_background(next, shifted, first, {}, distance, nullptr, page.crop);
    check(accepted_gradient && accepted_gradient->gap.height() == distance - page.crop.height(),
          "a long step uses the verified background through the entire gap");
    for (int fault : {0, 1, 2, 3}) {
        auto edited = shifted;
        if (fault == 0) edited.row(page.crop.top + 12)[page.width - 25] ^= 1;
        if (fault == 1) edited.row(page.crop.top - 12)[page.width / 2] ^= 1;
        if (fault == 2) edited.row(page.crop.bottom + 19)[2] ^= 1;
        check(!panels.moving_background(next, edited, first, {}, distance + (fault == 3), nullptr, page.crop),
              "a changed control, article or background cannot corroborate scrolling");
    }
}
} // namespace

void verify_centered_menus() {
    centered_join(96);
    centered_join(163);
    menu_background();
    conflicting_menus();
    for (const auto axis : {wsnip::ScrollAxis::Vertical, wsnip::ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (int period : {1, 8}) moving_paper(mirrored, period, axis);
}
