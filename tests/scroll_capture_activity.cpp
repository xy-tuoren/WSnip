#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_reflow_fixture.hpp"
#include "scroll_rebound_fixture.hpp"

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

void stationary_reflow() {
    using namespace scroll_detail;
    constexpr int w = 640, h = 400;
    const auto page = scroll_fixture::wrapped_text(w, 2400, 6781, true);
    const auto fill = [](Image& image, int x, int y, int width, int height, uint32_t color) {
        for (int i = 0; i < height; ++i) std::fill_n(image.row(y + i) + x, width, color);
    };
    for (int sign : {1, -1}) for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (int variant : {0, 1, 2}) {
            ScrollStitcher stitch(axis);
            const auto orient = [=](Image pixels) { return axis == ScrollAxis::Vertical ? std::move(pixels) : transpose(pixels); };
            const auto view = [&](int distance, bool reflow = false) {
                const int top = sign > 0 ? distance : page.height() - h - distance;
                auto image = page.crop({0, top, w, top + h});
                if (reflow) {
                    fill(image, w - 15, 0, 15, h, 0xffd6d8da);
                    for (int y : {51, 163, 289}) {
                        const int x = variant == 0 ? 398 : variant == 1 ? y - 30 : 40;
                        fill(image, x, y, variant == 2 ? 560 : 192, 21, 0xffffffff);
                        fill(image, x + 23, y + 4, 98, 6, 0xff505356);
                    }
                }
                return image;
            };
            for (int d = 0; d <= 1500; d += 100) stitch.ingest(orient(view(d)));
            const auto initial = orient(stitch.finish());
            check(stitch.position() == sign * 1500 && initial.height() == h + 1500, "capture repeated release cards");
            auto hover = view(1500);
            fill(hover, 100, 43, 26, 17, 0xff8a9ead);
            fill(hover, 431, 262, 32, 21, 0xff88a6c5);
            check(stitch.ingest(orient(hover)) == ScrollStep::Unchanged &&
                  stitch.ingest(orient(view(1500, true))) == ScrollStep::Unchanged &&
                  stitch.ingest(orient(view(1500, true))) == ScrollStep::Unchanged &&
                  stitch.position() == sign * 1500 && same(initial, orient(stitch.finish())),
                  "a hover and a changing scrollbar keep the same verified card");
            int distance = 1500;
            for (int step : {70, 12}) {
                distance += step;
                const auto moved = view(distance, true);
                check(stitch.ingest(orient(moved)) == ScrollStep::Extended && stitch.position() == sign * distance,
                      "measure the next small movement after line wrapping");
                const auto result = orient(stitch.finish());
                const int origin = sign > 0 ? 0 : distance - 1500;
                const int next = sign > 0 ? h + distance - step : 0;
                const int source = sign > 0 ? h - step : 0;
                check(result.height() == h + distance && same(initial, result.crop({0, origin, w, origin + initial.height()})) &&
                      same(moved.crop({0, source, w, source + step}), result.crop({0, next, w, next + step})),
                      "reflow appends only the verified new pixels without repainting older text");
            }
            check(stitch.undo() && stitch.undo() && same(initial, orient(stitch.finish())),
                  "a hover or a track change does not consume an undo step");
        }

    // A broad fixed list on just one side, two stationary sidebars and
    // repeated rows are all insufficient to prove the position.
    for (int layout : {0, 1, 2, 3}) {
        Image old(w, h, 0xffffffff);
        for (int y = 0; y < h; ++y) {
            if (layout == 3) std::copy_n(page.row(y % 48), w, old.row(y));
            else {
                if (layout != 1) std::copy_n(page.row(y), layout == 2 ? 220 : 300, old.row(y));
                if (layout != 0) std::copy_n(page.row(y) + 350, layout == 2 ? 216 : 290, old.row(y) + (layout == 2 ? 424 : 350));
            }
        }
        auto changed = old;
        fill(changed, w - 15, 0, 15, h, 0xffd6d8da);
        fill(changed, 274, 156, 76, 36, 0xff666666);
        check(!layout_motion({old, old.bounds(), 0}, changed, {}, false), "a sidebar or periodic list cannot anchor a reflow");
    }
}

void scrollbar_rebound() {
    using Page = scroll_fixture::ReboundPage;
    using Check = ScrollStitcher::EdgeCheck;
    enum class Case { Short, Normal, Shadow, NotAtEdge, Fixed, Reading, ThinText, Tick, Divider, Center,
                      MovingBack, SingleRule, WrongSpeed, BeforePrevious, LargeReturn };
    for (bool down : {true, false}) for (int dpi : {96, 120, 144, 168, 192, 240, 288}) {
        const Page page{down, dpi};
        const int sign = down ? 1 : -1;
        const auto edge = down ? ScrollEdge::End : ScrollEdge::Start;
        for (auto test : {Case::Short, Case::Normal, Case::Shadow, Case::NotAtEdge, Case::Fixed, Case::Reading,
                          Case::ThinText, Case::Tick, Case::Divider, Case::Center, Case::MovingBack,
                          Case::SingleRule, Case::WrongSpeed, Case::BeforePrevious, Case::LargeReturn}) {
            ScrollStitcher stitch;
            const int border = test == Case::Shadow ? 3 : 0;
            const int extra = test == Case::Short ? 2 : test == Case::SingleRule ? 1 : test == Case::LargeReturn ? 76 : 12;
            const int inset = test == Case::NotAtEdge ? 10 : 0;
            const auto feed = [&](Image image, int pos) {
                const auto bounds = image.bounds();
                stitch.ingest_capture(std::move(image), bounds);
                if (stitch.position() != sign * pos) throw std::runtime_error("scrollbar fixture at " + std::to_string(stitch.position()) + " instead of " +
                    std::to_string(pos) + " at " + std::to_string(dpi) + " DPI, case " + std::to_string(static_cast<int>(test)));
            };
            for (int pos = 0; pos <= 480; pos += 80) {
                const int gap = test == Case::Fixed ? 0 : test == Case::WrongSpeed && pos == 480 ? 39 : -1;
                feed(page.frame(pos, gap, border), pos);
            }
            if (test == Case::BeforePrevious) feed(page.frame(page.end + 3, 5), page.end + 3);
            const auto prior = stitch.finish();
            auto peak = page.frame(page.end + extra, inset, border);
            auto* line = peak.row(page.row(page.h - 3));
            if (test == Case::Divider) std::fill_n(line, page.w - page.scaled(15), 0xff333333);
            if (test == Case::SingleRule)
                std::fill_n(peak.row(page.row(page.h - 1)), page.w - page.scaled(15), 0xff551122);
            if (test == Case::ThinText) line[6] = 0xff111111;
            if (test == Case::Tick) line[page.w - page.scaled(16) - 1] = 0xff333333;
            if (test == Case::Center) line[page.w / 2] = 0xff333333;
            feed(std::move(peak), page.end + extra);
            feed(page.frame(page.end, test == Case::Reading ? 6 : inset, border), page.end);
            const auto mark = stitch.begin_visual_rebound();
            if (test == Case::MovingBack) {
                check(mark == edge && stitch.check_edge_push() == Check::Waiting, "observe the first settled thumb");
                feed(page.frame(page.end - 14, 8), page.end - 14);
                stitch.check_edge_push();
                check(stitch.check_edge_push() == Check::Stale && !stitch.reached_edge(),
                      "a thumb that moves away during confirmation invalidates the return");
            } else if (test == Case::Short || test == Case::Normal || test == Case::Shadow) {
                if (mark != edge || stitch.check_edge_push() != Check::Waiting || stitch.check_edge_push() != Check::Reached)
                    throw std::runtime_error("verify the thumb and blank edge at " + std::to_string(dpi) + " DPI, case " +
                                             std::to_string(static_cast<int>(test)));
                const auto result = stitch.finish();
                check(stitch.reached_edge() == edge && result.height() == page.page.height(),
                      "the blank stretch is removed after two checks");
                for (int y = 0; y < result.height(); ++y)
                    check(std::equal(result.row(y) + border, result.row(y) + page.w - page.scaled(16),
                                     page.page.row(y) + border), "a visual rebound keeps every visible article pixel");
                check(stitch.undo(), "a settled visual rebound keeps a valid undo step");
                const auto undone = stitch.finish();
                if (!same(undone, prior)) {
                    const auto diff = std::ranges::mismatch(undone.pixels(), prior.pixels());
                    const auto changed = diff.in1 - undone.pixels().begin();
                    throw std::runtime_error("restored " + std::to_string(undone.height()) + " first mismatch " +
                        std::to_string(changed % page.w) + "," + std::to_string(changed / page.w) +
                        " on " + std::to_string(dpi) + " DPI");
                }
                continue;
            } else if (mark) {
                throw std::runtime_error("false visual rebound at " + std::to_string(dpi) + " DPI, case " +
                                         std::to_string(static_cast<int>(test)));
            }
            check(stitch.content_length() == page.page.height() + extra,
                  "do not crop a real reversal or an unverified margin");
        }
    }
}

void wide_thumb_with_conflict() {
    const scroll_fixture::ReboundPage page{false, 192};
    for (int conflict : {0, 1, 2}) {
        ScrollStitcher stitch;
        const Rect box{0, 0, page.w, page.h};
        for (int pos = 0; pos <= 480; pos += 80)
            stitch.ingest_capture(page.frame(pos, pos == 480 ? 39 : -1), box);
        const auto prior = stitch.finish();
        auto frame = page.frame(552);
        if (conflict == 1) frame.row(134)[112] ^= 0x00010000;
        if (conflict == 2) frame.row(94)[page.w - 4] ^= 0x00010000;
        const auto step = stitch.ingest_capture(std::move(frame), box);
        if (!conflict) {
            check(step == ScrollStep::Extended && stitch.position() == -552, "a wide moving thumb is not a page header");
        } else {
            check(step == ScrollStep::LostOverlap && stitch.position() == -480 && same(prior, stitch.finish()),
                  "a single conflicting article or track pixel vetoes the wide-thumb correction");
        }
    }
}

void whole_view_edge_animation() {
    using Check = ScrollStitcher::EdgeCheck;
    const scroll_fixture::ReflowPage page;
    const auto box = page.selection(page.height);
    for (bool large : {false, true}) {
        ScrollStitcher stitch;
        for (int pos : {0, 80, 160, 240, 320, 400}) stitch.ingest_capture(page.frame(pos, false), box);
        const auto mark = stitch.edge_mark(ScrollEdge::End);
        check(mark && stitch.begin_edge_push(ScrollEdge::End), "observe the whole article at the end");
        const auto before = stitch.finish();
        auto changed = page.frame(400, false);
        for (int y : {77, 181, 276, 410}) for (int j = 0; j < 21; ++j)
            std::fill_n(changed.row(y + j) + 43, large ? 185 : 4, 0xff777777);
        const auto result = stitch.ingest_capture(std::move(changed), box);
        check(stitch.position() == 400 && same(before, stitch.finish()), "stationary changes do not extend the page");
        if (large) {
            check(stitch.check_edge_push() == Check::Stale && !stitch.confirm_edge(*mark),
                  "a large animation cancels the pending whole-window edge");
        } else {
            check(result != ScrollStep::LostOverlap && stitch.check_edge_push() == Check::Waiting &&
                  stitch.check_edge_push() == Check::Reached, "a blinking caret does not block the page edge");
        }
    }
}

void reflow_above_and_below_selection() {
    const scroll_fixture::ReflowPage page;
    const Rect client{0, 0, page.width, page.height};
    const auto small = page.selection(84);
    const auto initial = page.frame(400, false);
    const auto wrapped = page.frame(400, true);
    const auto next = page.frame(470, true);
    {
        using scroll_detail::layout_motion;
        auto unrelated = wrapped;
        const auto other = page.frame(1050, false);
        std::copy_n(other.row(small.top), small.width() * small.height(), unrelated.row(small.top));
        check(!layout_motion({initial, small, 0}, unrelated, {}, false),
              "stationary surroundings cannot anchor an unrelated selection");
        auto frozen = next;
        std::copy_n(wrapped.row(small.top), small.width() * small.height(), frozen.row(small.top));
        check(!layout_motion({wrapped, small, 0}, frozen, {}, true),
              "the moving outside window cannot drag a static selection");
        check(!layout_motion({initial, small, 0}, next, {}, false),
              "a later scroll cannot establish that a missing reflow was stationary");
        auto partial = wrapped;
        for (int i : {0, 1}) {
            const int y = (2 * i + 1) * client.height() / 16;
            partial.row(y)[client.right - 4] = initial.row(y)[client.right - 4];
            const auto layout = layout_motion({initial, small, 0}, partial, {}, false);
            check((layout && layout->reflowed) == (i == 0), "only a track change at seven sampled heights can arm reflow");
        }
    }
    for (int dpi : {96, 144}) for (int height : {560, 500, 388, 220, 84}) for (int sign : {1, -1}) {
        const auto crop = page.selection(height);
        const auto plan = scroll_capture_plan(crop, client, dpi, ScrollAxis::Vertical);
        const auto box = crop.offset(0, -plan.extent.top);
        const auto band = plan.alignment.offset(0, -plan.extent.top);
        const int start = sign > 0 ? 0 : 1500;
        ScrollStitcher stitch;
        const auto feed = [&](int distance, bool wrap) {
            return stitch.ingest_capture(page.frame(start + sign * distance, wrap).crop(plan.extent), box, band);
        };
        for (int d = 0; d <= 400; d += 80) feed(d, false);
        // GDI can return identical captures on every sample while the
        // compositor-backed path reports just the first changed frame.
        check(feed(400, true) == ScrollStep::Unchanged && feed(400, true) == ScrollStep::Unchanged &&
              stitch.position() == 400 * sign,
              "a stationary reflow leaves the selected article in place");
        for (int d : {470, 482, 532})
            check(feed(d, true) == ScrollStep::Extended && stitch.position() == d * sign,
                  "advance through a reflow with the window and crop in agreement");
        check(same(stitch.finish(), page.expected(start, sign, crop)), "wrapping preserves the original rows at both DPIs");
    }
}

void split_horizontal_scan() {
    const auto article = scroll_fixture::article(560, 711, 9876);
    const auto view = [&](int pos) { return transpose(article.crop({150, pos, 370, pos + 320})); };
    constexpr Rect selection{16, 0, 304, 220};
    ScrollStitcher stitch(ScrollAxis::Horizontal);
    for (int pos : {0, 30, 51, 81, 102, 132, 162})
        stitch.observe_capture(view(pos), selection, true);
    // A scan of the first 34 desktop rows can be three pixels ahead of
    // the rest. Both these positions are newer than the previous capture.
    for (const int depth : {34, 1, 9, 16, 22, 31, 39, 40, 70}) {
        for (const bool bottom : {false, true}) for (const int delta : {3, -3}) {
            auto split = view(192);
            const auto other = view(192 + delta);
            const int top = bottom ? split.height() - depth : 0;
            for (int y = top; y < top + depth; ++y)
                std::copy_n(other.row(y), split.width(), split.row(y));
            check(stitch.needs_border_resample(split, selection) && stitch.mixed_scroll_positions(split, selection),
                  "Reject both reads of an advancing band at either end of a horizontal scan");
        }
    }
    for (int pos : {195, 212, 229, 259, 289, 319, 331, 347, 363, 391, 211, 241}) {
        auto frame = view(pos);
        check(!stitch.mixed_scroll_positions(frame, selection), "Accept the complete scan and keyboard reversal");
        stitch.observe_capture(std::move(frame), selection, true);
    }
    check(same(stitch.finish(), transpose(article.crop({150, 16, 370, 695}))),
          "Keep all 679 by 220 pixels after a partial repaint and keyboard takeover");
    // With 24 rows of blank padding the next row contains repeated strokes.
    // The narrow probe admits both -57 and +45. Widening resolves the tie.
    const auto padded = [&](int pos) {
        auto frame = view(pos);
        std::fill_n(frame.row(0), 24 * frame.width(), 0xffeef1eeu);
        return frame;
    };
    ScrollStitcher margin(ScrollAxis::Horizontal);
    for (int pos : {0, 30, 51, 81, 102, 132, 162}) margin.observe_capture(padded(pos), selection, true);
    for (int offset : {45, 63}) {
        auto split = padded(192);
        const auto edge = padded(162 + offset);
        std::copy_n(edge.row(24), edge.width(), split.row(24));
        check(margin.needs_border_resample(split, selection) && margin.mixed_scroll_positions(split, selection),
              "Resolve a one-row horizontal repaint beside a blank margin");
    }
    check(!margin.mixed_scroll_positions(padded(207), selection), "A stable blank margin is not a split scan");
}

void delayed_side_after_takeover() {
    const auto article = scroll_fixture::article(560, 711, 9876);
    constexpr Rect strip{0, 16, 220, 304};
    for (auto axis : {ScrollAxis::Horizontal, ScrollAxis::Vertical}) for (bool left : {false, true}) {
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image); };
        const auto selection = scroll_axes(strip, axis);
        const auto view = [&](int pos) { return article.crop({150, pos, 370, pos + 320}); };
        for (int old : {296, 280, 264, 248}) for (int depth : {2, 4, 8}) {
            ScrollStitcher stitch(axis);
            for (int pos : {0, 84, 164, old})
                stitch.observe_capture(orient(view(pos)), selection, true);
            check(stitch.position() == old, "establish movement before the split capture");
            auto split = view(311);
            const auto behind = view(296);
            const int x = left ? 0 : strip.width() - depth;
            for (int y = strip.top; y < strip.bottom; ++y)
                std::copy_n(behind.row(y) + x, depth, split.row(y) + x);
            auto frame = orient(std::move(split));
            check(stitch.needs_border_resample(frame, selection),
                  "resample when the outer edge and article show two different scroll positions");
            check(stitch.mixed_scroll_positions(frame, selection),
                  "reject a surviving split even if the second capture is also late");
            for (int pos : {311, 341, 356, 371, 391, 211, 187}) {
                auto clean = orient(view(pos));
                check(!stitch.mixed_scroll_positions(clean, selection), "a coherent return is immediately usable");
                stitch.observe_capture(std::move(clean), selection, true);
            }
            const auto expected = orient(article.crop({150, 16, 370, 695}));
            check(stitch.position() == 187 && same(stitch.finish(), expected),
                  "Page Up and a restarted Auto preserve the previously exposed edge pixels");
        }
        // A narrow, genuine sidebar may stay in place throughout every
        // scroll. Confirm motion in the earlier view before rejecting it.
        ScrollStitcher fixed(axis);
        const auto still = view(296);
        for (int pos : {0, 84, 164, 296, 311}) {
            auto frame = view(pos);
            const int x = left ? 0 : strip.width() - 4;
            for (int y = 0; y < frame.height(); ++y)
                std::copy_n(still.row(y) + x, 4, frame.row(y) + x);
            auto pixels = orient(std::move(frame));
            check(!fixed.mixed_scroll_positions(pixels, selection), "a fixed sidebar is not a split repaint");
            fixed.observe_capture(std::move(pixels), selection, true);
        }
        check(fixed.position() == 311, "continue past a stationary narrow strip");
    }
}

void sparse_repaint_after_small_step() {
    // At 150% the desktop sometimes showed just 15 px of travel along
    // a four-pixel rim even though the rest had advanced by 30 px.
    const auto page = scroll_fixture::article(560, 800, 9876);
    constexpr Rect crop{0, 16, 220, 304};
    for (auto axis : {ScrollAxis::Horizontal, ScrollAxis::Vertical}) for (bool reverse : {false, true}) {
        const auto orient = [axis, reverse](Image image) {
            if (reverse) {
                for (int y = 0; y < image.height() / 2; ++y)
                    std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
            }
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto view = [&](int pos) { return page.crop({150, pos, 370, pos + 320}); };
        const auto selection = scroll_axes(crop, axis);
        ScrollStitcher stitch(axis);
        for (int pos : {0, 24, 72, 96, 114, 162, 180, 216, 234, 240, 256, 272, 304, 320, 366, 368})
            stitch.observe_capture(orient(view(pos)), selection, true);
        auto partial = view(398);
        const auto earlier = view(383);
        for (int y = 0; y < partial.height(); ++y)
            std::copy_n(earlier.row(y) + 216, 4, partial.row(y) + 216);
        const auto torn = orient(std::move(partial));
        check(stitch.needs_border_resample(torn, selection) && stitch.mixed_scroll_positions(torn, selection),
              "recognize a sparse edge between the previous and the current scroll positions");
        for (int pos : {398, 413, 428, 473, 480, 420, 440}) {
            auto clean = orient(view(pos));
            check(!stitch.mixed_scroll_positions(clean, selection), "accept each complete edge after the partial repaint");
            stitch.observe_capture(std::move(clean), selection, true);
        }
        check(same(stitch.finish(), orient(page.crop({150, 16, 370, 784}))),
              "preserve every pixel along the formerly mixed border through reversal");
    }
}

void repeated_pattern_on_repainting_edge() {
    const auto page = scroll_fixture::article(560, 1300, 9876);
    constexpr Rect crop{0, 16, 220, 304};
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image image) {
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto view = [&](int pos) { return page.crop({150, pos, 370, pos + 320}); };
        const auto selection = scroll_axes(crop, axis);
        ScrollStitcher stitch(axis);
        for (int pos : {0, 64, 128, 176, 248, 320, 392, 416, 418})
            stitch.observe_capture(orient(view(pos)), selection, true);
        check(stitch.position() == 418, "reach the repeated two-pixel margin");
        const auto full = orient(view(448));
        check(!stitch.mixed_scroll_positions(full, selection), "allow a repeated pattern consistent with the article");
        auto partial = view(448);
        const auto earlier = view(433);
        for (int y = 0; y < partial.height(); ++y)
            std::copy_n(earlier.row(y), 2, partial.row(y));
        const auto torn = orient(std::move(partial));
        check(stitch.mixed_scroll_positions(torn, selection) && stitch.needs_border_resample(torn, selection),
              "resample a repeated margin when none of its possible displacements match the article");
    }
}

void blank_corner_during_takeover() {
    constexpr Rect crop{0, 16, 220, 304};
    for (bool genuine : {false, true}) for (bool reverse : {false, true})
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        auto page = scroll_fixture::article(560, 711, 9876);
        const auto erase = [](Image& image, int x, int y) {
            for (int row = y; row < y + 43; ++row) std::fill_n(image.row(row) + x, 22, 0xfff7f4e8);
        };
        if (genuine) erase(page, 348, 564);
        const auto orient = [=](Image image) {
            if (reverse) {
                for (int y = 0; y < image.height() / 2; ++y)
                    std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
            }
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto view = [&](int pos) { return page.crop({150, pos, 370, pos + 320}); };
        const auto selected = scroll_axes(crop, axis);
        ScrollStitcher stitch(axis);
        const auto feed = [&](int pos) { stitch.observe_capture(orient(view(pos)), selected, true); };
        for (int pos : {0, 84, 164, 202, 241, 260}) feed(pos);
        auto redraw = view(303);
        erase(redraw, 198, 261);
        const auto clean = view(303);
        int missing = 0;
        for (size_t i = 0; i < clean.pixels().size(); ++i) missing += clean.pixels()[i] != redraw.pixels()[i];
        check(missing == (genuine ? 0 : 297), "reproduce the blank corner seen before Page Up");
        check(stitch.uncertain_edge_frame(orient(redraw), selected) == !genuine,
              "only recheck a blank corner that contradicts the earlier article");
        check(!stitch.uncertain_edge_frame(orient(clean), selected), "accept an intact corner immediately");
        for (int pos : {303, 341, 371, 391, 211, 187}) feed(pos);
        check(same(stitch.finish(), orient(page.crop({150, 16, 370, 695}))),
              "preserve both printed text and genuine whitespace through keyboard takeover");
    }
}

void shifted_edge_tile() {
    const auto page = scroll_fixture::article(560, 711, 9876);
    constexpr Rect crop{0, 16, 220, 304};
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool reverse : {false, true}) {
        const auto orient = [=](Image image) {
            if (reverse) {
                for (int y = 0; y < image.height() / 2; ++y)
                    std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
            }
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto selection = scroll_axes(crop, axis);
        const auto view = [&](int pos) { return page.crop({150, pos, 370, pos + 320}); };
        for (int prior : {220, 245, 251}) for (int shift : {1, -16, 0}) {
            ScrollStitcher stitch(axis);
            const auto feed = [&](Image image) { stitch.observe_capture(orient(std::move(image)), selection, true); };
            for (int pos : {0, 84, 164, 202, prior}) feed(view(pos));
            // The rest of the desktop has refreshed, including the entire
            // outline. Only this small block is one composition away.
            auto partial = view(260);
            auto alt = view(260 + shift);
            if (!shift) std::fill(alt.pixels().begin(), alt.pixels().end(), 0xff3069a4);
            const auto copy_tile = [&](Image& out, int top) {
                for (int y = 295; y < 304; ++y) std::copy_n(alt.row(y) + 180, 18, out.row(y + top) + 180);
            };
            copy_tile(partial, 0);
            feed(std::move(partial));
            feed(view(275));
            auto pending = page.crop({150, 16, 370, 275 + crop.bottom});
            copy_tile(pending, 260 - crop.top);
            check(same(stitch.finish(), orient(std::move(pending))), "a single later view cannot replace a block");
            feed(view(311));
            if (shift) {
                check(stitch.undo() && stitch.undo() && same(stitch.finish(),
                      orient(page.crop({150, 16, 370, 260 + crop.bottom}))),
                      "undo restores the confirmed article without resurrecting the shifted block");
                for (int pos : {275, 311}) feed(view(pos));
            }
            for (int pos : {341, 371, 391, 211, 223}) feed(view(pos));
            auto expected = page.crop({150, 16, 370, 391 + crop.bottom});
            if (!shift) copy_tile(expected, 260 - crop.top);
            const auto result = orient(std::move(expected));
            check(stitch.position() == (reverse ? -223 : 223) && same(stitch.finish(), result),
                  shift ? "restore a shifted edge block before keyboard takeover" : "preserve an unrelated graphic");
            check(same(stitch.preview(900, 900).image, result), "preview and export agree after a partial refresh");
        }
    }
}

void delayed_text_across_repaints() {
    constexpr Rect crop{0, 16, 220, 304};
    const auto page = scroll_fixture::article(560, 800, 9876);
    for (const auto axis : {ScrollAxis::Horizontal, ScrollAxis::Vertical}) for (bool reverse : {false, true}) {
        const auto orient = [=](Image image) {
            if (reverse) {
                for (int y = 0; y < image.height() / 2; ++y)
                    std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
            }
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto selection = scroll_axes(crop, axis);
        for (bool graphic : {false, true}) {
            auto paper = page;
            auto settled = page;
            for (int y = 479; y < 539; ++y) {
                std::fill_n(paper.row(y) + 150, 18, 0xfff7f4e8);
                if (graphic) std::fill_n(settled.row(y) + 150, 18, 0xff48936c);
            }
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) {
                const auto& source = pos <= 272 ? paper : settled;
                stitch.observe_capture(orient(source.crop({150, pos, 370, pos + 320})), selection, true);
            };
            for (int pos : {0, 24, 48, 72, 96, 114, 132, 162, 180, 228, 240, 256, 272, 288}) feed(pos);
            check(same(stitch.finish(), orient(paper.crop({150, 16, 370, 592}))),
                  "keep blank paper until two independent views confirm the ink");
            for (int pos : {334, 350, 366, 368, 398, 443, 473, 480, 420, 440}) feed(pos);
            const auto expected = orient((graphic ? paper : page).crop({150, 16, 370, 784}));
            check(same(stitch.finish(), expected) && same(stitch.preview(900, 900).image, expected),
                  "recover late text behind the advancing edge without copying an unrelated graphic");
            if (graphic) continue;
            for (const auto& [from, to] : {std::pair{162, 180}, std::pair{228, 228}, std::pair{228, 272}}) {
                // The first five rows of text were either cut in half at the
                // seam or already committed before the rest of the tile went blank.
                ScrollStitcher split(axis);
                for (int pos : {0, 24, 48, 72, 96, 114, 132, 162, 180, 228, 240, 256, 272, 288, 334, 350, 366}) {
                    const auto& source = pos >= from && pos <= to ? paper : page;
                    split.observe_capture(orient(source.crop({150, pos, 370, pos + 320})), selection, true);
                }
                check(same(split.finish(), orient(page.crop({150, 16, 370, 670}))),
                      "complete clipped glyphs without replacing the correctly committed part of a line");
            }
            ScrollStitcher changing(axis);
            for (int pos : {0, 24, 48, 72, 96, 114, 132, 162, 180, 228, 240}) {
                auto frame = (pos <= 180 ? paper : page).crop({150, pos, 370, pos + 320});
                if (pos == 240) frame.row(484 - pos)[0] = 0xff006644;
                changing.observe_capture(orient(std::move(frame)), selection, true);
            }
            auto intact = page.crop({150, 16, 370, 544});
            for (int y = 479; y < 484; ++y) std::fill_n(intact.row(y - 16), 18, 0xfff7f4e8);
            check(same(changing.finish(), orient(std::move(intact))),
                  "ignore a changing graphic immediately outside the previously captured seam");
        }
    }
}

void delayed_corner_text() {
    constexpr Rect crop{0, 16, 220, 304};
    const auto page = scroll_fixture::article(560, 800, 9876);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool reverse : {false, true})
    for (bool left : {false, true}) for (bool graphic : {false, true}) {
        const auto orient = [=](Image image) {
            if (reverse) {
                for (int y = 0; y < image.height() / 2; ++y)
                    std::swap_ranges(image.row(y), image.row(y) + image.width(), image.row(image.height() - 1 - y));
            }
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto selection = scroll_axes(crop, axis);
        ScrollStitcher stitch(axis);
        // One unfinished region spans three newly exposed strips. It moves
        // with the page, so even the first overlap can look consistent.
        const auto view = [&](int pos, int length, bool unfinished) {
            auto image = page.crop({150, pos, 370, pos + length});
            for (int y = std::max(394, pos); y < std::min(pos + length, 454); ++y) {
                auto* row = image.row(y - pos) + (left ? 0 : 196);
                if (unfinished) std::fill_n(row, 24, 0xfff7f4e8);
                else if (graphic) std::fill_n(row, 24, 0xff3069a4);
            }
            return orient(std::move(image));
        };
        const auto feed = [&](int pos) { stitch.observe_capture(view(pos, 320, pos <= 150), selection, true); };
        for (int pos : {0, 24, 72, 96, 132, 150, 168}) feed(pos);
        const auto pending = view(16, 456, true);
        check(same(stitch.finish(), pending), "wait for a second overlapping view before replacing blank paper");
        if (!left && !graphic) {
            const auto clean = view(16, 456, false);
            int missed = 0;
            for (size_t i = 0; i < clean.pixels().size(); ++i) missed += clean.pixels()[i] != pending.pixels()[i];
            check(missed == 423, "reproduce the missing ink in the Windows 11 horizontal takeover");
        }
        feed(198);
        check(same(stitch.finish(), view(16, 486, graphic)), "restore only confirmed text across the three strips");
        check(stitch.undo() && stitch.undo() && same(stitch.finish(), view(16, 438, graphic)),
              "undo keeps the confirmed corner text");
        for (int pos : {168, 198, 228, 240, 256, 272, 302, 332, 362, 368, 383, 413, 458, 480, 420, 440}) feed(pos);
        const auto expected = view(16, 768, graphic);
        check(same(stitch.finish(), expected) && same(stitch.preview(900, 900).image, expected),
              "the corner survives takeover, reversal and export without adding a graphic");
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
    split_horizontal_scan();
    delayed_side_after_takeover();
    sparse_repaint_after_small_step();
    repeated_pattern_on_repainting_edge();
    blank_corner_during_takeover();
    delayed_corner_text();
    delayed_text_across_repaints();
    shifted_edge_tile();
    recovered_page_edge();
    stationary_reflow();
    whole_view_edge_animation();
    scrollbar_rebound();
    wide_thumb_with_conflict();
    reflow_above_and_below_selection();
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
