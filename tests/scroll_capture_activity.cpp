#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_reflow_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
void check(bool condition, const char* error) { if (!condition) throw std::runtime_error(error); }
bool same(const Image& a, const Image& b) {
    return a.bounds() == b.bounds() && std::equal(a.pixels().begin(), a.pixels().end(), b.pixels().begin());
}

// A temporary overlay or a mixed desktop frame can hide the last wheel
// step. The final view must prove both its offset and the newly seen edge.
void recovered_page_edge() {
    constexpr int w = 220, h = 320, left = 32, right = 284, end = 160;
    constexpr Rect crop{0, 118, w, 202};
    Image article(w, right - left + end);
    for (int y = 0; y < article.height(); ++y)
        for (int x = 0; x < w; ++x)
            article.row(y)[x] = 0xff000000u | ((0xbb7c32u + y * 2677u + x * 5531u) & 0xffffffu);
    const auto frame = [&](int offset) {
        Image view(w, h, 0xff526070u);
        for (int y = left; y < right; ++y) std::copy_n(article.row(offset + y - left), w, view.row(y));
        return view;
    };
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (int sign : {1, -1}) {
        const auto orient = [&](Image pixels) { return axis == ScrollAxis::Vertical ? std::move(pixels) : transpose(pixels); };
        const auto selected = scroll_axes(crop, axis);
        const auto edge = sign > 0 ? ScrollEdge::End : ScrollEdge::Start;
        const int start = sign > 0 ? 0 : end, finish = end - start;
        const auto expected = orient(article.crop({0, sign > 0 ? crop.top - left : 0, w,
            sign > 0 ? article.height() : end + crop.bottom - left}));
        for (int distance : {1, 3, 15, 36, 48}) for (int fault : {0, 1, 2, 3, 4, 5}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](Image source) { return stitch.ingest_capture(orient(std::move(source)), selected); };
            const int prior = finish - sign * distance;
            feed(frame(start));
            feed(frame(start + sign * 112));
            feed(frame(prior));
            const auto mark = stitch.edge_mark(edge);
            check(mark && stitch.position() == prior - start, "reach the final short step");
            Image overlay(w, h, 0xff383838u);
            if (fault == 1) {
                const auto new_view = frame(finish);
                overlay = frame(prior);
                for (int y = 0; y < h; ++y) std::copy_n(new_view.row(y), w / 2, overlay.row(y));
            } else if (fault == 2) {
                overlay = frame(finish);
                for (int y = crop.top; y < crop.bottom; ++y) std::fill_n(overlay.row(y), w, 0xff383838u);
            } else if (fault >= 3) {
                // Only the border next to the new edge is late. Exercise
                // both sides of that border and the stale old desktop rows.
                overlay = frame(finish);
                const int seam = sign > 0 ? crop.bottom : crop.top;
                const auto old = frame(prior);
                for (int i = 0; i < 4; ++i) {
                    const int y = seam + ((fault == 3) == (sign > 0) ? i : -i - 1);
                    if (fault == 5) std::copy_n(old.row(y), w, overlay.row(y));
                    else std::fill_n(overlay.row(y), w, 0xff383838u);
                }
            }
            if (fault == 4 && distance == 36) {
                // A late overlapping strip is safe to replace only when
                // the candidate replays the previous article exactly.
                for (int offset : {-1, 6, 12, 24}) {
                    ScrollStitcher conflict(axis);
                    for (int pos : {start, start + sign * 112, prior})
                        conflict.ingest_capture(orient(frame(pos)), selected);
                    conflict.ingest_capture(orient(overlay), selected);
                    const auto original = conflict.finish();
                    auto other = frame(finish);
                    const int y = sign > 0 ? crop.bottom + offset : crop.top - 1 - offset;
                    other.row(y)[w / 2] ^= 0x00555555u;
                    conflict.ingest_capture(orient(std::move(other)), selected);
                    check(conflict.position() == finish - start && same(conflict.finish(), original),
                          "an unverified change cannot rewrite the last strip");
                }
            }
            const auto observed = feed(std::move(overlay));
            if (fault < 3)
                check(observed == ScrollStep::LostOverlap && !stitch.edge_mark(edge),
                      "a covered or torn view cannot supply the page end");
            if (fault == 3)
                check(stitch.begin_edge_push(edge) && stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Waiting,
                      "begin the outward wheel while the exterior rim is still pending");
            feed(frame(finish));
            check(stitch.position() == finish - start && !stitch.confirm_edge(*mark), "old wheel observations expire");
            const auto fresh = stitch.edge_mark(edge);
            if (fault == 3) {
                check(stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Waiting &&
                      stitch.check_edge_push() == ScrollStitcher::EdgeCheck::Reached,
                      "settle a manual push twice after the last delayed border arrives");
            } else {
                check(fresh && stitch.confirm_edge(*fresh), "a newly verified movement can establish the end after a lost frame");
            }
            check(same(stitch.finish(), expected) && same(stitch.preview(w, article.height()).image, expected),
                  "recover the outer pixels after a lost frame and stop before the fixed rail");
            check(stitch.undo() && stitch.position() == prior - start, "repair does not add a separate undo step");
        }
    }
}

void delayed_outline() {
    // A scrolling capture must not clip new rows to a stale
    // rectangle. Give the sampler a fresh read only when it asks for one.
    for (bool horizontal : {false, true}) {
        const auto axis = horizontal ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        const auto article = horizontal ? scroll_fixture::article(560, 711, 9876)
                                        : scroll_fixture::article(320, 951, 9876);
        const Rect viewport = horizontal ? Rect{150, 0, 370, 320} : Rect{16, 0, 304, 560};
        const Rect box = horizontal ? Rect{0, 16, 220, 304} : Rect{0, 150, 288, 370};
        const auto orient = [=](const Image& frame) { return horizontal ? transpose(frame) : frame; };
        const auto selection = scroll_axes(box, axis);
        const int delta = horizontal ? 30 : 28;
        const auto before = article.crop(viewport);
        const auto next = article.crop(viewport.offset(0, delta));
        const auto start = orient(before), complete = orient(next);
        const auto expected = orient(article.crop({viewport.left, box.top, viewport.right, box.bottom + delta}));
        const auto verify = [&](bool late, int mask, int edge, int outside) {
            auto split = late ? next : before;
            const auto& border = late ? before : next;
            for (int y = box.top - outside; y < box.bottom + outside; ++y) {
                for (int x = 0; x < box.width(); ++x) {
                    if (((mask & 1) && y < box.top + edge) || ((mask & 2) && y >= box.bottom - edge) ||
                        ((mask & 4) && x < edge) || ((mask & 8) && x >= box.width() - edge))
                        split.row(y)[x] = border.row(y)[x];
                }
            }
            ScrollStitcher stitch(axis);
            stitch.observe_capture(start, selection, false);
            auto captured = orient(split);
            if (stitch.needs_border_resample(captured, selection)) captured = complete;
            stitch.observe_capture(std::move(captured), selection, true);
            stitch.observe_capture(complete, selection, true);
            check(stitch.position() == delta && same(stitch.finish(), expected),
                  "a split outline must never leave a seam in the exported strip");
        };
        for (bool late : {false, true}) for (int mask : {1, 2, 3, 4, 8, 12, 15})
            for (int edge : {1, 2, 4, 8}) for (int outside : {2, 3, 4}) verify(late, mask, edge, outside);
    }
    const auto page = scroll_fixture::article(320, 1000, 9876);
    constexpr Rect strip{0, 238, 320, 322};
    for (bool fixed : {true, false}) {
        const auto frame = [&](int pos) {
            auto pixels = page.crop({0, pos, 320, pos + 560});
            if (fixed) {
                scroll_fixture::directories(pixels, true, true, 0, 560, 0);
                for (int y = 0; y < pixels.height(); ++y) pixels.row(y)[119] = pixels.row(y)[201] = 0xff606067;
            }
            return pixels;
        };
        for (int start = 0; start < 17; ++start) {
            ScrollStitcher stitch;
            stitch.ingest_capture(frame(start), strip);
            for (int d : {0, 3, 16, 30, 76, 205})
                check(!stitch.needs_border_resample(frame(start + d), strip),
                      "ordinary small movements, blank lines and fixed directories need no extra capture");
        }
    }
}

void partial_composition() {
    // The desktop texture can contain wide strips from different moments.
    // Use a complete replacement only when the real sampler would request it.
    for (bool horizontal : {false, true}) {
        const auto axis = horizontal ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
        const auto article = horizontal ? scroll_fixture::article(560, 711, 9876)
                                        : scroll_fixture::article(320, 951, 9876);
        const Rect viewport = horizontal ? Rect{150, 0, 370, 320} : Rect{16, 0, 304, 560};
        const Rect box = horizontal ? Rect{0, 16, 220, 304} : Rect{0, 150, 288, 370};
        const auto selection = scroll_axes(box, axis);
        const auto orient = [=](const Image& frame) { return horizontal ? transpose(frame) : frame; };
        const auto verify = [&](int start, int prior_step, int delta, int cut, bool columns, bool trailing) {
            const auto before = article.crop(viewport.offset(0, start));
            const auto after = article.crop(viewport.offset(0, start + delta));
            auto split = before;
            for (int y = 0; y < before.height(); ++y)
                for (int x = 0; x < before.width(); ++x)
                    if (((columns ? x : y) >= cut) == trailing) split.row(y)[x] = after.row(y)[x];
            ScrollStitcher stitch(axis);
            stitch.observe_capture(orient(article.crop(viewport.offset(0, start - prior_step))), selection, false);
            if (prior_step) stitch.observe_capture(orient(before), selection, true);
            check(stitch.position() == prior_step, "establish the requested direction before a partial composition");
            auto frame = orient(split);
            if (stitch.needs_border_resample(frame, selection)) frame = orient(after);
            const auto observed = stitch.observe_capture(std::move(frame), selection, true);
            check(observed != ScrollStep::LostOverlap, "a split presentation must not force an automatic rollback");
            const auto expected = orient(article.crop({viewport.left, start + box.top + std::min(-prior_step, delta),
                                                        viewport.right, start + box.bottom + std::max(-prior_step, delta)}));
            if (stitch.position() != prior_step)
                check(stitch.position() == prior_step + delta && same(stitch.finish(), expected),
                      "never commit the stale half of a scrolling viewport");
            stitch.observe_capture(orient(after), selection, true);
            check(stitch.position() == prior_step + delta && same(stitch.finish(), expected),
                  "a complete sample must resolve both halves of the viewport");
        };

        for (bool reverse : {false, true}) for (bool trailing : {false, true}) {
            const int initial = reverse ? 132 : 0;
            const int first_step = (reverse ? -1 : 1) * (horizontal ? 30 : 27);
            for (int y : {box.top + 45, box.bottom - 77, box.top + box.height() / 2})
                verify(initial, 0, first_step, y, false, trailing);
            for (int x : {box.width() / 3, box.width() - 43})
                verify(initial, 0, first_step, x, true, trailing);
            for (int step : {1, 3, 5, 8})
                verify(reverse ? 180 + step : 59 + step, reverse ? -21 : 21, reverse ? -step : step,
                       trailing ? 35 : box.width() - 35, true, trailing);
        }
        // A split within the leading or trailing blank line may leave no
        // visible ink until a few rows inside the crop.
        if (horizontal) {
            verify(0, 0, 30, 301, false, false);
            for (int cut = 21; cut <= 24; ++cut) verify(132, 0, -30, cut, false, true);
            verify(185, -21, -5, 21, false, true);
            verify(190, -21, -27, 298, false, false);
        } else {
            verify(194, -21, -14, 363, false, false);
            verify(75, 21, 16, 362, false, false);
            verify(186, -21, -23, 156, false, true);
        }
    }
}

void partial_border_update() {
    constexpr int width = 320, height = 560, start = 500, delta = 205;
    constexpr Rect strip{0, 238, width, 322};
    const auto page = scroll_fixture::article(width, 1700, 1337);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (int layout : {1, 0, 2}) {
        const auto capture = [&](int offset) {
            auto pixels = page.crop({0, start + offset, width, start + offset + height});
            if (layout) scroll_fixture::directories(pixels, true, true, 0, height, 0, layout == 2);
            return pixels;
        };
        const auto orient = [&](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        const auto selected = scroll_axes(strip, axis);
        const auto initial = capture(0), scrolled = capture(delta);
        ScrollStitcher reference(axis);
        reference.ingest_capture(orient(initial), selected);
        check(reference.ingest_capture(orient(scrolled), selected) == ScrollStep::Extended,
              "the complete article can be located across a fling");
        auto partial = initial;
        int different = 0;
        for (int y = 0; y < height; ++y) {
            // The 144 DPI desktop delivered rows 235..238 and 321..324
            // from the next paint before the other rows.
            if ((y < 235 || y >= 239) && (y < 321 || y >= 325)) continue;
            for (int x = 0; x < width; ++x) different += partial.row(y)[x] != scrolled.row(y)[x];
            std::copy_n(scrolled.row(y), width, partial.row(y));
        }
        ScrollStitcher stitch(axis);
        stitch.observe_capture(orient(initial), selected, false);
        const auto before = stitch.finish();
        check(different == (layout ? 952 : 1388), "reproduce both captured border differences");
        check(stitch.observe_capture(orient(partial), selected, true) == ScrollStep::Unchanged &&
              stitch.position() == 0 && !stitch.can_undo() && same(stitch.finish(), before),
              "keep the last coherent frame while the two border bands update first");
        const auto full = stitch.observe_capture(orient(scrolled), selected, true);
        check(full == ScrollStep::Extended && stitch.position() == delta && same(stitch.finish(), reference.finish()),
              "a partial border repaint must not displace the reference for the first fling");
        check(stitch.undo() && same(stitch.finish(), before), "undo the complete fling, retaining the starting strip");
    }
}

}

void verify_scroll_capture_activity() {
    partial_border_update();
    partial_composition();
    delayed_outline();
    recovered_page_edge();
    using namespace wsnip;
    const auto page = scroll_fixture::article(260, 1300, 6341);
    const auto ad = scroll_fixture::insert_ad(page, 96, 36);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [&](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        for (int band : {0, 1, 2}) {
            const Rect rows = band ? Rect{0, 136, 260, 220} : Rect{0, 0, 260, 340};
            const auto selected = scroll_axes(rows, axis);
            const auto viewport = [&](const Image& source, int offset) {
                auto image = source.crop({0, offset, 260, offset + 340});
                if (band == 2) // Fixed app chrome above and below the selected web content.
                    for (int y = 0; y < 340; ++y) if (y < 31 || y >= 310)
                        std::copy_n(page.row(y), 260, image.row(y));
                return orient(std::move(image));
            };
            for (int scenario : {0, 1, 2}) { // A transient ad, a persistent ad or a dismissed popup.
                ScrollStitcher stitch(axis);
                const auto origin = viewport(page, 0);
                check(stitch.observe_capture(origin, selected, false) == ScrollStep::Started, "accept the initial idle frame");
                check(stitch.needs_idle_capture(), "allow a late article load to supply a starting candidate");
                auto idle = viewport(ad, 0);
                if (scenario == 2) {
                    idle = origin;
                    for (int y = 70; y < 195; ++y) std::fill_n(idle.row(y) + 54, 155, 0xff282838);
                }
                const auto preview = stitch.preview(80, 140);
                check(!stitch.observe_capture(idle, selected, false) && !stitch.observe_capture(idle, selected, false),
                      "idle samples are not alignment evidence");
                const auto after = stitch.preview(80, 140);
                check(same(preview.image, after.image) && preview.viewport == after.viewport && preview.output_size == after.output_size &&
                      !stitch.can_undo() && same(stitch.finish(), origin.crop(selected)), "preserve the preview and unscrolled export");
                if (scenario == 1) check(!stitch.observe_capture(idle, selected, true), "a gesture can precede its first repaint");
                if (scenario == 2) stitch.observe_capture(origin, selected, true);
                const auto& expected = scenario == 1 ? ad : page;
                for (int n : {40, 80, 120, 160, 200}) {
                    const auto step = stitch.observe_capture(viewport(expected, n), selected, true);
                    if (step != ScrollStep::Extended || stitch.position() != n)
                        throw std::runtime_error("Expected offset " + std::to_string(n) + ", got " + std::to_string(stitch.position()) +
                            ", band " + std::to_string(band) + ", scenario " + std::to_string(scenario));
                }
                auto expected_rows = rows;
                expected_rows.bottom += 200;
                check(same(stitch.finish(), orient(expected.crop(expected_rows))), "no idle modal, stale article or repeated rows in the long image");
                check(!stitch.needs_idle_capture(), "stop reading idle images once the document has extended");
                const auto distant = viewport(expected, 900);
                check(stitch.observe_capture(distant, selected, true) == ScrollStep::LostOverlap, "genuine loss is reported");
                const auto aligned = viewport(expected, 200);
                check(!stitch.observe_capture(aligned, selected, false) && stitch.position() == 200 &&
                      same(stitch.finish(), orient(expected.crop(expected_rows))), "an idle return cannot clear the loss or replace existing rows");
                check(stitch.observe_capture(aligned, selected, true).has_value(), "a real gesture can recheck the known position");
                while (stitch.can_undo()) check(stitch.undo(), "restore all confirmed steps");
                check(!stitch.needs_idle_capture() && stitch.position() == 0,
                      "undoing to the first viewport does not let idle changes replace it");
            }
        }
    }
}

void verify_window_edge_coverage() {
    constexpr int w = 192, h = 800, end = 400;
    Image page(w, h + end);
    for (int y = 0; y < page.height(); ++y) for (int x = 0; x < w; ++x)
        page.row(y)[x] = 0xff000000u | ((0x13793u * y + 0x137fu * x) & 0xffffffu);
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto turn = [&](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        const auto window = scroll_axes({0, 0, w, h}, axis);
        for (const auto rows : {Rect{0, 340, w, 460}, Rect{0, 72, w, 192}, Rect{0, 168, w, 632}}) {
            const auto box = scroll_axes(rows, axis);
            const auto plan = scroll_capture_plan(box, window, 96, axis);
            check(plan.extent == window && intersect(box, plan.alignment) == box, "capture both window edges on either axis");
            if (rows.height() > 400) check(plan.alignment == box, "outside pixels cannot locate a tall selection");
            if (rows.top == 340) check(plan.alignment != plan.extent, "the middle strip keeps its original alignment band");
            for (bool upward : {false, true}) for (bool first_push : {false, true}) {
                ScrollStitcher st(axis);
                const auto sample = [&](int distance) {
                    const int y = upward ? end - distance : distance;
                    return st.observe_capture(turn(page.crop({0, y, w, y + h})), box, true, plan.alignment);
                };
                check(sample(0) == ScrollStep::Started, "open window extent fixture");
                if (first_push) {
                    using Check = ScrollStitcher::EdgeCheck;
                    check(st.begin_edge_push(upward ? ScrollEdge::End : ScrollEdge::Start) &&
                          st.check_edge_push() == Check::Waiting && st.check_edge_push() == Check::Reached,
                          "remember the initial outward gesture only after two stable samples");
                    check(st.output_size() == Point{box.width(), box.height()}, "a first-frame push alone cannot add pixels");
                }
                for (int distance = 80; distance <= end; distance += 80)
                    check(sample(distance) == ScrollStep::Extended, "align independently from supplementary pixels");
                const int first = upward || first_push ? 0 : rows.top;
                const int last = !upward || first_push ? h + end : end + rows.bottom;
                const auto mark = st.edge_mark(upward ? ScrollEdge::Start : ScrollEdge::End);
                check(mark && st.confirm_edge(*mark), "confirm the opposite page end");
                const auto expected = turn(page.crop({0, first, w, last}));
                check(same(st.finish(), expected) && same(st.preview(w, h + end).image, expected),
                      "preview and export include only the window ends confirmed by actual motion");
            }
        }
    }
    const Rect strip{0, 340, w, 460}, bounds{0, 0, w, h};
    check(scroll_capture_plan(strip, {30, 0, w, h}, 192, ScrollAxis::Vertical).extent == strip,
          "a strip spanning two windows may not expand to either window edge");
    const auto plan = scroll_capture_plan(strip, bounds, 96, ScrollAxis::Vertical);
    for (bool settled : {false, true}) {
        ScrollStitcher st;
        const auto first = page.crop(bounds);
        st.ingest_capture(first, strip, plan.alignment);
        check(st.begin_edge_push(ScrollEdge::Start), "outward input on the initial page");
        st.check_edge_push();
        if (settled) st.check_edge_push();
        auto changed = first;
        for (int y = 0; y < 150; ++y) std::fill_n(changed.row(y), w, 0xff506070u);
        st.ingest_capture(std::move(changed), strip, plan.alignment);
        check(!st.edge_push_pending(), "a large stationary repaint cannot confirm the first edge");
        st.ingest_capture(page.crop(bounds.offset(0, 80)), strip, plan.alignment);
        check(same(st.finish(), page.crop({0, strip.top, w, strip.bottom + 80})),
              "an in-place animation invalidates the edge even after two stable readings");
    }
    for (bool fixed : {false, true}) {
        ScrollStitcher st;
        for (int y = 0; y <= end; y += 80) {
            auto view = page.crop({0, y, w, y + h});
            for (int k = 0; k < 60; ++k)
                std::copy_n(page.row((fixed ? 0 : 500 - y / 2) + k), w, view.row(740 + k));
            st.observe_capture(std::move(view), strip, true, plan.alignment);
        }
        const auto mark = st.edge_mark(ScrollEdge::End);
        check(mark && st.confirm_edge(*mark) && same(st.finish(), page.crop({0, strip.top, w, 1140})),
              "stop before the fixed or independently scrolling panel beyond the regular band");
    }
}
