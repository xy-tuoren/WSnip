#include "core/scroll_motion.hpp"
#include "core/scroll_stitcher.hpp"
#include "scroll_edge_fixture.hpp"

#include <stdexcept>

namespace {
using namespace wsnip;

void check(bool result, const char* failure) {
    if (!result) throw std::runtime_error(failure);
}

using scroll_fixture::test_texture;

void competing_directories() {
    constexpr int w = 384, h = 420, dy = 80, slow = 22;
    const auto page = scroll_fixture::article(w, h + dy, 597);
    const auto rail = test_texture(w, h + dy);
    const auto frame = [&](int body, int directory) {
        auto image = page.crop({0, body, w, body + h});
        for (int y = 0; y < h; ++y) {
            std::copy_n(rail.row(y + directory), w / 4, image.row(y));
            std::copy_n(rail.row(y + directory) + w * 3 / 4, w / 4, image.row(y) + w * 3 / 4);
        }
        return image;
    };
    const Rect selected{0, h - 98, w, h - 4};
    for (int speed : {slow, 0}) {
        const auto first = frame(0, 0), last = frame(dy, speed);
        for (bool reverse : {false, true}) {
            const auto result = scroll_detail::measure_motion(reverse ? last : first, reverse ? first : last,
                                                              selected, reverse ? -slow : slow);
            check(result.dy == (reverse ? -dy : dy) && result.touches_selection,
                  "two dense sidebars cannot outvote the motion of the article");
        }
    }
    const auto start = frame(0, 0);
    check(!scroll_detail::measure_motion(start, frame(0, slow), selected).dy,
          "changing directories alone do not indicate page movement");
    auto video = start;
    for (int y = 120; y < 300; ++y)
        std::copy_n(start.row(y + 80) + w * 7 / 16, w / 8, video.row(y) + w * 7 / 16);
    check(!scroll_detail::measure_motion(start, video, selected).dy, "a narrow embedded animation cannot decide motion");
    auto divided = start;
    for (int y = 0; y < h - dy; ++y) {
        std::copy_n(start.row(y + slow), w / 2, divided.row(y));
        std::copy_n(start.row(y + dy) + w / 2, w / 2, divided.row(y) + w / 2);
    }
    check(!scroll_detail::measure_motion(start, divided, selected).dy, "independent panes need a clear majority");
}

void repeated_crop() {
    constexpr int w = 288, h = 440, rows = 120, step = 60, period = 42;
    for (int top : {12, 160, h - rows}) {
        const Rect selected{0, top, w, top + rows};
        auto page = test_texture(w, h + step);
        for (int y = top + period; y < selected.bottom + step; ++y)
            std::copy_n(page.row(y - period), w, page.row(y));
        const auto a = page.crop({0, 0, w, h}), b = page.crop({0, step, w, h + step});
        const auto result = scroll_detail::measure_motion(a, b, selected, step - period);
        check(result.dy == step && !result.proposed_supported, "repeated labels must not hide the true step");
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            for (bool reverse : {false, true}) {
                ScrollStitcher stitch(axis);
                const auto feed = [&](const Image& image) {
                    return stitch.ingest_capture(axis == ScrollAxis::Vertical ? image : transpose(image),
                                                 scroll_axes(selected, axis));
                };
                feed(reverse ? b : a);
                const auto status = feed(reverse ? a : b);
                check(status == ScrollStep::Extended && stitch.position() == (reverse ? -step : step),
                      "recover a repeated crop from the surrounding unique article");
            }
        }
    }
}

void disjoint_crop() {
    constexpr int w = 256, h = 480, step = 314;
    const Rect selected{0, 192, w, 288};
    const auto page = test_texture(w, h + step);
    const auto first = page.crop({0, 0, w, h}), last = page.crop({0, step, w, h + step});
    const auto expected = page.crop({0, selected.top, w, selected.bottom + step});
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool reverse : {false, true}) {
        ScrollStitcher stitch(axis);
        const auto feed = [&](const Image& image) {
            return stitch.ingest_capture(axis == ScrollAxis::Vertical ? image : transpose(image), scroll_axes(selected, axis));
        };
        feed(reverse ? last : first);
        auto dirty = reverse ? first : last;
        dirty.row((h - step) / 2 + (reverse ? step : 0))[71] ^= 1;
        check(feed(dirty) == ScrollStep::LostOverlap && !stitch.can_undo(),
              "a changed pixel breaks a gap when neither crop remains in the overlap");
        check(feed(reverse ? first : last) == ScrollStep::Extended && stitch.position() == (reverse ? -step : step),
              "two separated crops can reconnect through a fully verified gap");
        const auto output = axis == ScrollAxis::Vertical ? stitch.finish() : transpose(stitch.finish());
        check(output.bounds() == expected.bounds() &&
              std::equal(output.pixels().begin(), output.pixels().end(), expected.pixels().begin()),
              "include each intervening pixel exactly once in document order");
        check(stitch.undo() && !stitch.can_undo(), "the verified gap remains a single undo step");
    }
}

void repeated_viewport() {
    constexpr int w = 256, h = 420, initial = 35, repeat = 72, last = initial + 117;
    const Rect selected{0, 280, w, 380};
    auto page = test_texture(w, h + last);
    for (int y = initial + selected.top; y < initial + selected.bottom; ++y)
        std::copy_n(page.row(y), w, page.row(y + repeat));
    ScrollStitcher stitch;
    const auto feed = [&](int offset) {
        return stitch.ingest_capture(page.crop({0, offset, w, offset + h}), selected);
    };
    check(feed(0) == ScrollStep::Started && feed(initial) == ScrollStep::Extended && stitch.position() == initial,
          "move to the first repeating paragraph");
    check(feed(initial + repeat) == ScrollStep::Unchanged && stitch.position() == initial,
          "motion outside the identical crop cannot move the recorded position");
    check(feed(last) == ScrollStep::Extended && stitch.position() == last,
          "after a repeated paragraph, measure from the last aligned window");
    const auto expected = page.crop({0, selected.top, w, selected.bottom + last}), output = stitch.finish();
    check(output.bounds() == expected.bounds() &&
          std::equal(output.pixels().begin(), output.pixels().end(), expected.pixels().begin()),
          "a repeated paragraph must remain in the exported image");
}

void steady_steps() {
    using namespace scroll_detail;
    constexpr int w = 352, h = 480, delta = 48;
    constexpr Rect narrow{0, 180, w, 300};
    for (const auto& page : {test_texture(w, h + delta), scroll_fixture::article(w, h + delta, 738)}) {
        const auto before = page.crop({0, 0, w, h}), after = page.crop({0, delta, w, h + delta});
        for (bool reverse : {true, false}) {
            const auto& first = reverse ? after : before;
            const auto& second = reverse ? before : after;
            const int step = reverse ? -delta : delta;
            check(exact_translation(first, second, narrow, step),
                  "an exact scroll can reuse fingerprints even when a glyph repeats scanlines");
            check(!exact_translation(first, second, narrow, step + 1), "a changed wheel speed requires a new match");
            check(continued_translation(first, second, narrow, step / 2) == step,
                  "recover the new wheel speed from distinct scanlines in the selection");
            check(!continued_translation(first, second, narrow, -step),
                  "a direction change must return to the normal bidirectional matcher");
            auto changed = second;
            changed.row(70)[9] ^= 1;
            check(!exact_translation(first, changed, narrow, step),
                  "one changed context pixel prevents reuse on an otherwise matching step");
            const Frame anchor(first), full(second), continued(second, anchor, step);
            for (int y = 0; y < h; ++y) for (int lane = 0; lane < bands; ++lane) {
                const auto& a = full.rows[y][lane];
                const auto& b = continued.rows[y][lane];
                check(a.hash == b.hash && a.mean == b.mean && a.range == b.range,
                      "reused and newly exposed rows must have the exact same fingerprints as a fresh frame");
            }
        }
    }
    auto page = test_texture(w, h + delta);
    for (int y = 37; y < h + delta; ++y) std::copy_n(page.row(y - 37), w, page.row(y));
    check(!exact_translation(page.crop({0, 0, w, h}), page.crop({0, delta, w, h + delta}), narrow, delta),
          "a repeating list cannot prove a wheel step, even with an exact pixel overlap");
    const Image blank(w, h, 0xffffffff);
    check(!exact_translation(blank, blank, narrow, delta) && !exact_translation(blank, blank, narrow, 0),
          "whitespace alone cannot enable row reuse");
}

void bars_with_directories() {
    using Page = scroll_fixture::ToolbarDirectoryPage;
    constexpr int w = Page::width, rail = Page::rail, first_jump = Page::first_step, last = Page::travel;
    for (bool header : {false, true}) for (bool reverse : {false, true}) {
        const Page page(header, reverse);
        const Rect selection = page.selection;
        const int start = page.first_row(), end = page.last_row();
        if (!reverse) {
            using namespace scroll_detail;
            ContextSample first{page.frame(0), selection};
            auto next = page.frame(first_jump);
            const auto move = measure_motion(first.image, next, selection);
            const Margins fixed = header ? Margins{48, 0} : Margins{0, 48};
            const int adjacent = header ? start - 1 : end;
            const auto join = [&] { return measured_travel(first.view(), next, move, {rail, rail}, fixed); };
            std::fill_n(next.row(adjacent), w, 0xff506070u);
            check(join().has_value(), "a repainted toolbar divider remains separate from the moving document");
            if (header) std::copy_n(first.image.row(adjacent + first_jump), w, next.row(adjacent));
            else std::copy_n(next.row(adjacent - first_jump), w, first.image.row(adjacent));
            check(!join(), "a row traveling with the article cannot confirm a previously guessed toolbar");
        }
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
            const int origin = reverse ? last : 0;
            const auto crop = scroll_axes(selection, axis);
            const auto expected = [&](int extra) {
                return orient(page.expected(extra));
            };
            ScrollStitcher stitch(axis);
            stitch.ingest_capture(orient(page.frame(origin)), crop);
            for (int jump : {first_jump, last}) {
                const int delta = reverse ? -jump : jump;
                const auto step = stitch.ingest_capture(orient(page.frame(origin + delta)), crop);
                check(step == ScrollStep::Extended && stitch.position() == delta,
                      "a short edge selection can cross a fixed toolbar and two stationary directories");
                const auto output = stitch.finish(), wanted = expected(jump);
                check(output.bounds() == wanted.bounds() &&
                      std::equal(output.pixels().begin(), output.pixels().end(), wanted.pixels().begin()),
                      "keep the toolbar once and the two directories below or above it, without repeating a label");
            }
            check(stitch.undo(), "undo the last fling beside a fixed toolbar");
            const auto undone = stitch.finish(), wanted = expected(first_jump);
            check(undone.bounds() == wanted.bounds() &&
                  std::equal(undone.pixels().begin(), undone.pixels().end(), wanted.pixels().begin()),
                  "restore the previous toolbar and directory bounds after undo");
            ScrollStitcher damaged(axis);
            damaged.ingest_capture(orient(page.frame(origin)), crop);
            auto changed = page.frame(page.offset(first_jump));
            const int row = (start + end) / 2 + (header ? 0 : -first_jump) + (reverse ? first_jump : 0);
            changed.row(row)[w / 2] ^= 1u;
            check(damaged.ingest_capture(orient(std::move(changed)), crop) == ScrollStep::LostOverlap && !damaged.can_undo(),
                  "one inconsistent body pixel across a toolbar fling blocks the entire join");
        }
    }
}

void button_across_directory() {
    using Page = scroll_fixture::ToolbarDirectoryPage;
    for (bool header : {false, true}) for (bool reverse : {false, true}) for (bool left : {false, true}) {
        const Page page(header, reverse, true);
        const auto orient = [left](Image image) {
            if (left) image.flip_horizontal();
            return image;
        };
        ScrollStitcher stitch;
        stitch.ingest_capture(orient(page.frame(page.offset(0))), page.selection);
        for (int offset : {page.first_step, page.travel}) {
            const auto step = stitch.ingest_capture(orient(page.frame(page.offset(offset))), page.selection);
            check(step == ScrollStep::Extended && stitch.position() == (reverse ? -offset : offset),
                  "a button covering the short crop can use stationary background witnessed outside it");
            const auto output = stitch.finish(), wanted = orient(page.expected(offset));
            check(output.bounds() == wanted.bounds() &&
                  std::equal(output.pixels().begin(), output.pixels().end(), wanted.pixels().begin()),
                  "a button over the right or left margin leaves one copy and no colored stripe");
        }
        const auto covered = [&](int position) {
            auto image = page.frame(position);
            for (int y = Page::edge; y < Page::height - Page::edge; ++y) {
                if (y >= page.first_row() && y < page.last_row()) continue;
                image.row(y)[Page::width - Page::rail / 2] = 0xff7f8f9fu;
            }
            return orient(std::move(image));
        };
        ScrollStitcher uncertain;
        uncertain.ingest_capture(covered(page.offset(0)), page.selection);
        check(uncertain.ingest_capture(covered(page.offset(page.first_step)), page.selection) == ScrollStep::LostOverlap &&
              !uncertain.can_undo(), "never infer a solid background across a persistent contrasting rule");
    }
}

void directory_beside_blank_rows() {
    constexpr int w = 384, h = 512, rail = 76, step = 48, jump = 188;
    constexpr Rect selected{0, 160, w, 296};
    constexpr uint32_t fill = 0xfff5f7f9u;
    auto page = test_texture(w, h + step + jump);
    for (int offset : {0, step}) for (int y = selected.top; y < selected.top + 14; ++y)
        std::fill_n(page.row(y + offset) + rail, w - rail, 0xffffffffu);
    const auto view = [&](int offset) {
        auto image = page.crop({0, offset, w, offset + h});
        for (int y = 0; y < h; ++y) {
            std::fill_n(image.row(y), rail, fill);
            if (y % 32 < 14) std::copy_n(page.row(y) + 16, rail - 16, image.row(y) + 16);
        }
        return image;
    };
    ScrollStitcher stitch;
    stitch.ingest_capture(view(0), selected);
    for (int offset : {step, step + jump}) {
        check(stitch.ingest_capture(view(offset), selected) == ScrollStep::Extended && stitch.position() == offset,
              "identical paragraph spacing beside a directory must not lock in a false header");
    }
    const auto output = stitch.finish();
    for (int y = 0; y < output.height(); ++y)
        check(std::equal(output.row(y) + rail, output.row(y) + w, page.row(y + selected.top) + rail),
              "keep all document rows behind the apparent header");
}

void labels_outside_crop() {
    using namespace scroll_detail;
    constexpr int w = 320, h = 520, step = 284, known = 52, wide = 78;
    const Rect selected{0, 206, w, 310};
    const auto page = test_texture(w, h + step);
    const auto background = [](int x) { return 0xffeeeeeeu + static_cast<unsigned>(x); };
    const auto view = [&](int offset, bool outside, int fault) {
        auto image = page.crop({0, offset, w, offset + h});
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < wide; ++x) image.row(y)[x] = background(x);
            if (y % 32 < 8) std::copy_n(page.row(y) + 7, known - 7, image.row(y) + 7);
            if (outside && y >= 375 && y < 390)
                std::copy_n(page.row(y) + known, wide - known, image.row(y) + known);
        }
        if (fault == 1 && offset) image.row(378)[known + 8] ^= 1u;
        if (fault == 2) image.row(selected.top + 45)[known + 4] ^= 1u;
        if (fault == 3 && offset) image.row(66)[w / 2] ^= 1u;
        return image;
    };
    for (bool mirror : {true, false}) for (bool reverse : {true, false}) for (int fault : {0, 1, 2, 3}) {
        auto a = view(reverse ? step : 0, true, fault);
        auto b = view(reverse ? 0 : step, true, fault);
        if (mirror) { a.flip_horizontal(); b.flip_horizontal(); }
        const PanelInsets panels = mirror ? PanelInsets{0, known} : PanelInsets{known, 0};
        const auto motion = measure_motion(a, b, selected);
        check(motion.dy == (reverse ? -step : step), "the article independently verifies this jump");
        const auto result = measured_travel({a, selected}, b, motion, panels, {});
        if (fault) {
            check(!result, "a changing label, selected ink or conflicting article pixel prevents widening a directory");
            continue;
        }
        check(result && result->panels.left == panels.left && result->panels.right == panels.right,
              "a wider off-crop label cannot resize a confirmed directory");
        auto expected = view(0, false, 0).crop({0, selected.bottom, w, selected.top + step});
        if (mirror) expected.flip_horizontal();
        check(result->gap.bounds() == expected.bounds() && std::ranges::equal(result->gap.pixels(), expected.pixels()),
              "the gap retains each column's background and no off-crop glyphs");
    }
}

void animated_article() {
    constexpr int w = 384, h = 620, distance = 196;
    constexpr Rect crop{0, 260, w, 380}, video{48, 310, w - 16, 460};
    const auto page = test_texture(w, h + distance);
    const auto frame = [&](int position, int phase, bool repeated) {
        auto image = page.crop({0, position, w, position + h});
        if (repeated) for (int y = 0; y < h; ++y) {
            const auto row = page.row((y + position) % 18);
            std::copy_n(row, video.left, image.row(y));
            std::copy_n(row + video.right, w - video.right, image.row(y) + video.right);
        }
        for (int y = video.top; y < video.bottom; ++y)
            std::fill_n(image.row(y - position) + video.left, video.width(), phase ? 0xff309977u : 0xff704bbau);
        return image;
    };
    for (bool reverse : {false, true}) for (int fault : {0, 1, 2, 3, 4, 5, 6}) {
        auto early = frame(0, 0, fault == 1);
        auto late = frame(distance, 1, fault == 1);
        if (fault == 2) late.row(video.top - distance - 8)[12] ^= 1u;
        if (fault == 3) late.row(video.bottom - distance + 10)[w / 2] ^= 1u;
        if (fault == 4) late.row(video.bottom - distance - 10)[w - 3] ^= 1u;
        if (fault == 5) std::fill_n(late.row(video.bottom - distance - 10) + w - 4, 2, 0xff181818u);
        if (fault == 6) {
            for (int y = video.top; y < video.bottom; ++y)
                std::fill_n(late.row(y - distance) + 150, 110, 0xff704bbau);
        }
        ScrollStitcher stitch;
        stitch.ingest_capture(reverse ? late : early, crop);
        const auto before = stitch.finish();
        const auto step = stitch.ingest_capture(reverse ? early : late, crop);
        if (fault) {
            check(step == ScrollStep::LostOverlap && !stitch.can_undo(),
                  "repeated side text or a conflict outside a changing illustration cannot establish a join");
            continue;
        }
        check(step == ScrollStep::Extended && stitch.position() == (reverse ? -distance : distance),
              "independent strokes beside a playing illustration confirm the article's displacement");
        const auto output = stitch.finish();
        check(output.height() == crop.height() + distance, "a changing illustration never adds its own height");
        for (int y = 0; y < output.height(); ++y) {
            const int original = crop.top + y;
            const auto expected = page.row(original);
            const bool moving_picture = original >= video.top && original < video.bottom;
            const int keep = moving_picture ? video.left : w;
            check(std::equal(output.row(y), output.row(y) + keep, expected) &&
                  std::equal(output.row(y) + video.right, output.row(y) + w, expected + video.right),
                  "all text outside the animation stays at its document row");
            if (moving_picture) {
                const uint32_t phase = reverse ? 0xff704bbau : 0xff309977u;
                check(std::all_of(output.row(y) + video.left, output.row(y) + video.right,
                                  [=](uint32_t color) { return color == phase; }),
                      "the illustration has a single phase across two disjoint selections and their gap");
            }
        }
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), before.pixels()),
              "undo after a gap restores the animation in the original short selection");
    }
    auto early = page.crop({0, 0, w, h}), late = early;
    for (int y = 100; y < 400; ++y)
        std::copy_n(early.row(y + distance) + video.left, video.width(), late.row(y) + video.left);
    ScrollStitcher animation;
    animation.ingest_capture(early, crop);
    animation.ingest_capture(late, crop);
    check(animation.position() == 0 && !animation.can_undo(), "a playing illustration cannot move a stationary page");
}

void animation_in_context() {
    constexpr int w = 384, h = 620;
    for (bool clipped : {false, true}) for (bool reverse : {false, true}) {
        const int dy = clipped ? 132 : 196;
        const int first = clipped ? 50 : 260;
        const int top = reverse ? h - first - 120 : first;
        const Rect crop{0, top, w, top + 120};
        const auto page = test_texture(w, h + dy);
        const int from = clipped ? 106 : 406, end = clipped ? 220 : 500;
        const Rect video{48, reverse ? h + dy - end : from, w - 16, reverse ? h + dy - from : end};
        const auto frame = [&](int y0, uint32_t color) {
            auto image = page.crop({0, y0, w, y0 + h});
            for (int y = std::max(y0, video.top); y < std::min(y0 + h, video.bottom); ++y)
                std::fill_n(image.row(y - y0) + video.left, video.width(), color);
            return image;
        };
        constexpr uint32_t old_color = 0xff00aa22u, new_color = 0xff443399u;
        const auto old = frame(reverse ? dy : 0, old_color);
        const auto next = frame(reverse ? 0 : dy, new_color);
        ScrollStitcher stitch;
        stitch.ingest_capture(old, crop);
        check(stitch.ingest_capture(next, crop) == ScrollStep::Extended, "verify motion across a clipped animation");
        const auto result = stitch.finish();
        auto expected = page.crop({0, top, w, crop.bottom + dy});
        for (int y = video.top; y < video.bottom; ++y)
            std::fill_n(expected.row(y - top) + video.left, video.width(), clipped ? old_color : new_color);
        check(std::ranges::equal(result.pixels(), expected.pixels()),
              "use the view with the complete image even when only the gap and new rows change");
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), old.crop(crop).pixels()),
              "gap-only or previous-frame repair must leave the old selection intact on undo");
    }
}

void animation_across_join() {
    constexpr int w = 480, h = 560, start = 90, distance = 136;
    const auto page = test_texture(w, h + start + distance);
    for (bool reverse : {false, true}) for (bool horizontal : {false, true}) {
        const int seam = reverse ? distance : h + start;
        const Rect video{60, reverse ? seam - 48 : seam - 150, w - 24, reverse ? seam + 150 : seam + 48};
        const auto orient = [=](Image image) { return horizontal ? transpose(image) : std::move(image); };
        const auto frame = [&](int position, uint32_t color) {
            auto image = page.crop({0, position, w, position + h});
            for (int y = std::max(video.top, position); y < std::min(video.bottom, position + h); ++y)
                std::fill_n(image.row(y - position) + video.left, video.width(), color);
            return orient(std::move(image));
        };
        constexpr uint32_t old_color = 0xff2266aau, new_color = 0xffb08080u;
        ScrollStitcher stitch(horizontal ? ScrollAxis::Horizontal : ScrollAxis::Vertical);
        stitch.ingest(frame(reverse ? distance + start : 0, old_color));
        check(stitch.ingest(frame(reverse ? distance : start, old_color)) == ScrollStep::Extended,
              "establish motion before a second frame of the animation");
        const auto before = stitch.finish();
        check(stitch.ingest(frame(reverse ? 0 : start + distance, new_color)) == ScrollStep::Extended,
              "extend across an animation at the write edge");
        const auto result = orient(stitch.finish());
        auto expected = page;
        for (int y = video.top; y < video.bottom; ++y)
            std::fill_n(expected.row(y) + video.left, video.width(), new_color);
        check(result.bounds() == page.bounds() && std::ranges::equal(result.pixels(), expected.pixels()),
              "the entire animation straddling the join must come from one view");
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), before.pixels()),
              "undo restores the old animation pixels across strip boundaries");
    }
}

void full_animated_article() {
    using namespace scroll_detail;
    constexpr int w = 480, h = 580, start = 64, step = 144;
    constexpr Rect video{80, 258, w - 44, 414};
    const auto page = test_texture(w, h + start + step);
    const auto frame = [&](int position, bool changed, bool fixed) {
        auto image = page.crop({0, position, w, position + h});
        if (fixed) for (int y = 0; y < h; ++y) {
            std::copy_n(page.row(y), 32, image.row(y));
            std::copy_n(page.row(y) + w - 32, 32, image.row(y) + w - 32);
        }
        for (int y = video.top; y < video.bottom; ++y)
            std::fill_n(image.row(y - position) + video.left, video.width(), changed ? 0xff0055bbu : 0xffaa6600u);
        return image;
    };
    const auto a = frame(start, false, true);
    auto b = frame(start + step, true, true);
    check(illustrated_step(a, b, {32, 32}, start) == step && illustrated_step(b, a, {32, 32}, -start) == -step,
          "a changing illustration between verified directories can continue a full capture in either direction");
    check(!illustrated_step(a, b, {32, 32}, 0) && !illustrated_step(a, b, {32, 32}, -start),
          "an animation cannot start or reverse a whole-window capture");
    b.row(12)[18] ^= 1u;
    check(!illustrated_step(a, b, {32, 32}, start), "a changed sidebar invalidates the full-frame fallback");
    for (bool reverse : {false, true}) {
        const auto first = frame(reverse ? start + step : 0, false, false);
        const auto middle = frame(start, false, false);
        const auto last = frame(reverse ? 0 : start + step, true, false);
        ScrollStitcher stitch;
        stitch.ingest(first);
        check(stitch.ingest(middle) == ScrollStep::Extended, "establish article motion before animation");
        const auto prior = stitch.finish();
        check(stitch.ingest(last) == ScrollStep::Extended && stitch.position() == (reverse ? -1 : 1) * (start + step),
              "continue a full view through the changed area");
        const auto image = stitch.finish();
        check(image.bounds() == page.bounds(), "the illustration cannot change the page extent");
        for (int y = 0; y < image.height(); ++y) {
            const bool animated = y >= video.top && y < video.bottom;
            check(std::equal(image.row(y), image.row(y) + (animated ? video.left : w), page.row(y)) &&
                  std::equal(image.row(y) + video.right, image.row(y) + w, page.row(y) + video.right),
                  "full-width animation keeps every surrounding pixel at its page position");
        }
        check(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), prior.pixels()),
              "undo after a changing illustration restores the previous picture");
    }
}

void independent_sidebar_motion() {
    using namespace scroll_detail;
    constexpr int w = 384, h = 620, toolbar = 82, slow = 72;
    const Rect selected{0, 390, w, 515};
    const auto master = test_texture(w, h + slow);
    const auto first = master.crop({0, 0, w, h});
    auto next = master.crop({0, slow, w, h + slow});
    for (int y = toolbar; y < h; ++y)
        std::fill_n(next.row(y) + w / 4, w / 2, 0xff303030u);
    const auto motion = measure_motion(first, next, selected);
    check(motion.dy == slow && motion.spans_overlap && !motion.spans_article,
          "moving sidebars and a collapsing title need independent evidence from the article");
    ContextSample original{first, selected};
    check(!measured_travel(original.view(), next, motion, {}, {}),
          "a completely replaced article cannot be treated as an animation between directories");
    ScrollStitcher stitch;
    stitch.ingest_capture(first, selected);
    stitch.ingest_capture(next, selected);
    check(!stitch.can_undo() && stitch.position() == 0, "do not move a lost page to the new sidebar position");
}

void moving_margin_over_whitespace() {
    using namespace scroll_detail;
    constexpr int w = 420, h = 520, first = 112, next = 132;
    const auto page = test_texture(w, h + first + next);
    const auto make = [&](int step, int other, bool repeated) {
        Image frame(w, h, 0xfffafafau);
        for (int y = 0; y < h; ++y) {
            const int row = repeated ? (y + step) % 21 : y + step;
            std::copy_n(page.row(row) + 52, 40, frame.row(y) + 52);
            if (other >= 0) std::copy_n(page.row(other + y) + w - 90, 38, frame.row(y) + w - 90);
        }
        return frame;
    };
    for (const int problem : {0, 1, 2, 3}) {
        const auto a = make(0, problem == 2 ? 0 : -1, problem == 3);
        const auto b = make(problem == 1 ? 0 : first, problem == 2 ? first : -1, problem == 3);
        const auto c = make(first + next, problem == 2 ? first + 48 : -1, problem == 3);
        const auto proposal = continued_margin_step(a, b, c, first, {48, 48});
        if (problem) check(!proposal, "a new or repeating margin, or two different speeds, cannot cross blank text");
        else {
            check(proposal == next, "a column verified in both steps can propose a jump over blank text");
            check(!continued_margin_step(b, c, a, next, {48, 48}), "margin continuity does not decide a reversal");
            auto stationary = b, scrolling = c;
            for (int y = 0; y < h; ++y) {
                std::copy_n(page.row(y) + 120, 196, stationary.row(y) + 120);
                std::copy_n(page.row(y) + 120, 196, scrolling.row(y) + 120);
            }
            MotionEvidence motion;
            motion.dy = continued_margin_step(a, stationary, scrolling, first, {48, 48});
            motion.tracked_margin = true;
            ContextSample sample{stationary, {0, 168, w, 340}};
            check(motion.dy == next && !measured_travel(sample.view(), scrolling, motion, {48, 48}, {}),
                  "even a previously verified moving margin cannot drag stationary text");
        }
    }
}

void divider_outside_crop() {
    constexpr int w = 320, h = 520, step = 244;
    const auto page = test_texture(w, h + step);
    for (const int bar : {2, 46}) for (const bool top : {true, false}) {
        const Rect selected = top ? Rect{0, 58, w, 148} : Rect{0, h - 148, w, h - 58};
        const auto frame = [&](int offset, bool conflict) {
            auto image = page.crop({0, offset, w, h + offset});
            for (int i = 0; i < bar; ++i) {
                auto* row = image.row(top ? i : h - 1 - i);
                const auto color = i == bar - 1 ? 0xff888888u : offset ? 0xff101010u : 0xff202020u;
                std::fill_n(row, w, color);
                if (conflict && i == bar - 1) row[13] ^= 0x11u;
            }
            return image;
        };
        for (bool mismatch : {false, true}) {
            ScrollStitcher stitch;
            stitch.ingest_capture(frame(0, false), selected);
            const auto step_result = stitch.ingest_capture(frame(step, mismatch), selected);
            if (mismatch) {
                check(step_result == ScrollStep::LostOverlap && !stitch.can_undo(),
                      "a moving or incomplete divider cannot excuse a conflicting outer strip");
                continue;
            }
            const auto result = stitch.finish(), wanted = page.crop({0, selected.top, w, selected.bottom + step});
            check(step_result == ScrollStep::Extended && result.bounds() == wanted.bounds() &&
                  std::equal(result.pixels().begin(), result.pixels().end(), wanted.pixels().begin()),
                  "a fixed divider keeps a translucent toolbar outside the verified article");
        }
    }
}

void shadow_outside_crop() {
    constexpr int w = 320, h = 520, edge = 52;
    constexpr Rect selected{0, 208, w, 312};
    // At 285 one crop barely overlaps. At 330 neither does. At 360 the
    // bar consumes over a third of the remaining overlap.
    for (int step : {285, 330, 360, 376}) for (bool top : {true, false}) for (bool reverse : {true, false}) {
        const auto page = test_texture(w, h + step);
        const auto frame = [&](int offset, int fault) {
            auto image = page.crop({0, offset, w, h + offset});
            const auto row = [&](int i) { return image.row(top ? i : h - 1 - i); };
            for (int i = 0; i < edge; ++i)
                std::fill_n(row(i), w, i == edge - 1 ? 0xff585858u : offset ? 0xffdadadau : 0xffe5e5e5u);
            constexpr int opacity[]{34, 17, 9, 4};
            for (int i = 0; i < 4; ++i) {
                const unsigned scale = 255u - (fault == 2 && i == 2 ? 20u : static_cast<unsigned>(opacity[i]));
                auto* line = row(edge + i);
                for (int x = 0; x < w; ++x) {
                    uint32_t dark = 0xff000000u;
                    for (int bit : {0, 8, 16}) dark |= ((((line[x] >> bit) & 255u) * scale + 127) / 255) << bit;
                    line[x] = dark;
                }
            }
            if (fault == 1) row(edge + 1)[7] ^= 1u;
            if (fault == 3) row(edge + 8)[w / 2] ^= 1u;
            return image;
        };
        for (int fault : {0, 1, 2, 3}) {
            auto first = frame(0, top ? 0 : fault);
            auto next = frame(step, top ? fault : 0);
            if (reverse) std::swap(first, next);
            ScrollStitcher stitch;
            stitch.ingest_capture(std::move(first), selected);
            const auto status = stitch.ingest_capture(std::move(next), selected);
            if (fault || step == 376) {
                check(status == ScrollStep::LostOverlap && !stitch.can_undo(),
                      "too little overlap, a non-monotone shadow or one changed pixel stops the join");
                continue;
            }
            const auto expected = page.crop({0, selected.top, w, selected.bottom + step});
            const auto actual = stitch.finish();
            check(status == ScrollStep::Extended && actual.bounds() == expected.bounds() &&
                  std::ranges::equal(actual.pixels(), expected.pixels()),
                  "take every shaded article pixel from the opposing unobstructed view");
        }
    }
}

void borderless_toolbar() {
    using Page = scroll_fixture::BorderlessBarPage;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool top : {true, false})
        for (bool reverse : {true, false}) for (const int jump : {Page::first_step, 350}) {
            const Page page(top, reverse, jump == 350);
            const auto crop = scroll_axes(page.selection, axis);
            const auto orient = [=](Image pixels) {
                if (axis == ScrollAxis::Horizontal) return transpose(pixels);
                return pixels;
            };
            for (int fault : {0, 1, 2}) {
                ScrollStitcher stitch(axis);
                stitch.ingest_capture(orient(page.frame(page.offset(0))), crop);
                auto last = page.frame(page.offset(jump));
                if (fault == 1) last.row(top ? 22 : page.height - 23)[63] ^= 1u;
                if (fault == 2) last.row((page.height - jump) / 2 + (reverse ? jump : 0))[page.width / 2] ^= 1u;
                const auto status = stitch.ingest_capture(orient(std::move(last)), crop);
                if (fault) {
                    check(status == ScrollStep::LostOverlap && !stitch.can_undo(),
                          "a repaint inside the toolbar or the article invalidates a borderless join");
                    continue;
                }
                const auto expect = page.expected(jump);
                const auto output = orient(stitch.finish());
                check(status == ScrollStep::Extended && stitch.position() == (reverse ? -jump : jump) &&
                      output.bounds() == expect.bounds() && std::ranges::equal(output.pixels(), expect.pixels()),
                      "an unchanged toolbar outside the selection is not part of the moving article");
                check(stitch.undo() && stitch.position() == 0 && !stitch.can_undo(),
                      "undo the entire jump across a borderless toolbar");
            }
        }
}

void repeated_ink() {
    using namespace scroll_detail;
    for (int w : {32, 137, 256, 385}) {
        auto page = test_texture(w, 80);
        for (int y = 1; y < page.height(); ++y) {
            if (y % 9 == 0) continue;
            std::copy_n(page.row(y - 1), w, page.row(y));
            if (y % 2 == 0) page.row(y)[(y * 13) % w] ^= 0x010400u;
        }
        const Frame frame(page);
        const int width = scrollbar_start(w);
        for (int y = 0; y < page.height(); ++y) for (int lane = 0; lane < bands; ++lane) {
            const int left = lane * width / bands;
            const int right = std::max(left + 1, (lane + 1) * width / bands);
            int low = 1020, high = 0, sum = 0;
            uint32_t hash = 2166136261u;
            for (int x = left; x < right; ++x) {
                const auto pixel = page.row(y)[x];
                hash = (hash ^ (pixel & 0xffffffu)) * 16777619u;
                const int value = static_cast<int>((pixel & 255) + ((pixel >> 8) & 255) * 2 + ((pixel >> 16) & 255));
                low = std::min(low, value);
                high = std::max(high, value);
                sum += value;
            }
            const auto& sampled = frame.rows[y][lane];
            check(sampled.hash == hash && sampled.mean == sum / (right - left) && sampled.range == high - low,
                  "a single changed pixel anywhere in a repeated band forces a fresh sample");
        }
    }
}

void context_keys() {
    using namespace scroll_detail;
    constexpr int w = 245, h = 544;
    const Rect selected{0, 210, w, 330};
    ContextSample capture{test_texture(w, h), selected};
    for (int i : {0, 1, 0, 2, 3, 4, 5, 0, 1}) {
        const int start = i % 3 * 16;
        const Rect band{0, start, w, h - 40 + start};
        const Rect body{i / 3 * 11, 50, w - i / 3 * 3, band.height() - 50};
        const auto cached = capture.view(band);
        const ContextRows original(capture.image, band);
        const auto expected = context_landmarks(original, body);
        check(context_landmarks(cached.image, body) == expected, "the cache distinguishes equal-height bands and sidebars");
        check(context_landmarks(cached.image, body.offset(0, 10)) == expected,
              "narrowing a vertical search does not alter the source keys");
    }
    const Rect upper{0, 0, w, h - 60}, lower = upper.offset(0, 60);
    ContextSample next{capture.image, selected};
    const auto down = measure_motion(capture.view(upper).image, next.view(lower).image, selected, 60);
    const auto up = measure_motion(capture.view(lower).image, next.view(upper).image, selected, -60);
    check(down.dy == 60 && up.dy == -60 && down.proposed_supported && up.proposed_supported,
          "the motion cache keys both views by their actual band even when heights coincide");
    check(capture.keys.motion.marks.size() == static_cast<size_t>(lower.height()) &&
          next.keys.motion.marks.size() == static_cast<size_t>(upper.height()),
          "retain at most one band of motion marks per capture");
    const auto shared = measure_motion(capture.view(lower).image, capture.view(upper).image, selected);
    check(shared.dy == -60 && capture.keys.motion.band == lower,
          "measuring two regions of one image never invalidates the anchor during a comparison");
    check(!measure_motion(next.view(upper).image, next.view(upper).image, selected).dy,
          "repeating the same frame never creates motion from cached marks");
    const Rect tall{0, 0, 72, ContextKeyCache::max_rows + 1};
    ContextSample oversized{test_texture(tall.width(), tall.height()), tall};
    check(context_landmarks(oversized.view().image, tall) == context_landmarks(oversized.image, tall) &&
          oversized.keys.entries.front().rows.empty(), "an oversized frame skips the key cache without losing matches");
    check(!measure_motion(oversized.view().image, oversized.image, tall).dy && oversized.keys.motion.marks.empty(),
          "very tall views do not retain motion marks");
    auto replacement = capture.image;
    for (int x = 0; x < w; ++x) replacement.row(226)[x] ^= 0xff00u;
    const auto keys = context_landmarks(capture.view().image, selected);
    capture = ContextSample{std::move(replacement), selected};
    const auto fresh = context_landmarks(capture.view().image, selected);
    check(capture.keys.motion.marks.empty(), "replacing the capture invalidates all previous motion marks");
    check(keys != fresh && fresh == context_landmarks(capture.image, selected),
          "a new capture never inherits the previous image's key cache");
}
} // namespace

void verify_scroll_motion() {
    competing_directories();
    repeated_crop();
    disjoint_crop();
    repeated_viewport();
    steady_steps();
    bars_with_directories();
    button_across_directory();
    directory_beside_blank_rows();
    labels_outside_crop();
    animated_article();
    animation_in_context();
    animation_across_join();
    full_animated_article();
    independent_sidebar_motion();
    moving_margin_over_whitespace();
    divider_outside_crop();
    borderless_toolbar();
    shadow_outside_crop();
    repeated_ink();
    context_keys();
}
