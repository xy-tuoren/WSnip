#include "core/scroll_stitcher.hpp"
#include "core/scroll_motion.hpp"
#include "scroll_article_fixture.hpp"
#include "scroll_directory_fixture.hpp"
#include "scroll_gutter_fixture.hpp"

#include <cstdlib>
#include <stdexcept>
#include <string>

namespace {
// Hold the physical selection and document constant. The alignment band
// grows with the monitor DPI and can reach the edges of the source window.
void verify_physical_fling() {
    using namespace wsnip;
    constexpr Rect client{0, 0, 320, 560}, selected{0, 238, 320, 322};
    constexpr int origin = 500;
    const auto paper = scroll_fixture::article(client.width(), 1700, 1337);
    enum class Side { Directory, Borderless, Hatch };
    for (auto side : {Side::Directory, Side::Borderless, Side::Hatch}) {
        const auto frame = [&](int offset) {
            auto pixels = paper.crop(client.offset(0, origin + offset));
            if (side == Side::Hatch) scroll_fixture::gutters(pixels, origin + offset, 0);
            else scroll_fixture::directories(pixels, true, true, 0, client.height(), 0, side == Side::Borderless);
            return pixels;
        };
        auto expected = paper.crop({0, origin + selected.top - 190, selected.right, origin + selected.bottom + 388});
        if (side == Side::Hatch) scroll_fixture::gutters(expected, origin + selected.top - 190, selected.top - 190);
        else {
            // The lower boundary clips three pixels of the next label.
            scroll_fixture::directories(expected, true, true, 0, selected.height() - 3, selected.top, side == Side::Borderless);
        }
        for (int dpi : {96, 110, 120, 124, 132, 144, 192}) {
            const auto plan = scroll_capture_plan(selected, client, dpi, ScrollAxis::Vertical);
            ScrollStitcher stitch;
            const auto feed = [&](int offset) {
                stitch.ingest_capture(frame(offset), selected, plan.alignment);
                if (stitch.position() != offset)
                    throw std::runtime_error("Physical fling lost position at " + std::to_string(dpi) + " DPI");
            };
            feed(0);
            feed(205);
            if (!stitch.undo() || stitch.position() != 0 || stitch.can_undo())
                throw std::runtime_error("Undo the first fling in one step");
            for (int offset : {0, 205, 278, 388, 278, 112, -52, -190}) feed(offset);
            const auto actual = stitch.finish();
            if (actual.bounds() != expected.bounds() || !std::ranges::equal(actual.pixels(), expected.pixels()))
                throw std::runtime_error("Preserve physical rows and both margins at " + std::to_string(dpi) + " DPI");
        }
    }
}

void verify_late_header() {
    using namespace wsnip;
    constexpr int width = 384, height = 540, first = 55, last = 312, header = 95;
    auto page = scroll_fixture::article(width, height + last, 2637);
    // The heading moves with the page before it sticks. There is a
    // blank strip below its text and no full-width separator.
    for (int y = 0; y < header; ++y) {
        auto* row = page.row(first + y);
        std::fill_n(row, width, 0xfff7f4e8u);
        if (y < 10 || y >= header - 15) continue;
        for (int x = 15; x < width * 3 / 4; ++x)
            if ((x - 15) % 27 < 13 && (x + y * 2) % 7 < 3) row[x] = 0xff093667u;
    }
    const auto view = [&](int at) {
        auto shot = page.crop({0, at, width, at + height});
        if (at > first)
            for (int y = 0; y < header; ++y) std::copy_n(page.row(y + first), width, shot.row(y));
        return shot;
    };
    const auto earlier = view(first), later = view(last);
    constexpr Rect crop{0, 124, width, 248};
    const auto expected = earlier.crop({0, crop.bottom, width, crop.top + last - first});
    for (bool down : {false, true}) {
        const auto& a = down ? earlier : later;
        const auto& b = down ? later : earlier;
        const auto motion = scroll_detail::measure_motion(a, b, crop);
        const auto joined = scroll_detail::verified_margin_travel({a, crop}, b, motion);
        if (!joined || joined->dy != (down ? last - first : first - last) ||
            !std::ranges::equal(joined->gap.pixels(), expected.pixels()))
            throw std::runtime_error("Fill a narrow gap in either direction below an unchanged toolbar");
        if (scroll_detail::verified_margin_travel({a, {0, 64, width, 188}}, b, motion))
            throw std::runtime_error("Do not crop off any part of a selected heading");
    }
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        ScrollStitcher scroll(axis);
        scroll.ingest(orient(view(0)));
        if (scroll.ingest(orient(view(first))) != ScrollStep::Extended || scroll.position() != first)
            throw std::runtime_error("Move the heading into place before the fling");
        const auto before = scroll.finish();
        if (scroll.ingest(orient(view(last))) != ScrollStep::Extended || scroll.position() != last)
            throw std::runtime_error("Continue below a stationary heading with no divider");
        const auto image = scroll.finish();
        if (!std::ranges::equal(image.pixels(), orient(page).pixels()) || !scroll.undo() ||
            !std::ranges::equal(scroll.finish().pixels(), before.pixels()))
            throw std::runtime_error("Keep only the original heading and undo the entire last movement");
    }
}

// Two menus move with the document until they independently reach the
// same upper edge. There is no toolbar or dividing line across the page.
void verify_stopping_directories() {
    using namespace wsnip;
    constexpr int w = 480, h = 512, left = 96, right = 384, stop = 83;
    constexpr int jump = 219, settled = 304, last = 413;
    constexpr uint32_t paper = 0xfff7f4e8u;
    auto doc = scroll_fixture::article(w, h + last, 97);
    for (int y = 0; y < doc.height(); ++y) {
        for (int x = 0; x < w; ++x) {
            if (x >= left && x < right) continue;
            const bool ink = y < h + stop && y % 23 < 7 && (x + y / 23) % 7 < 4;
            doc.row(y)[x] = ink ? 0xff253210u + ((y * 113 + x * 61) & 0x6fffu) : paper;
        }
    }
    const auto view = [&](int pos, int extra = 0) {
        auto image = doc.crop({0, pos, w, pos + h});
        for (int y = 0; y < h; ++y) {
            std::copy_n(doc.row(y + std::min(pos, stop)), left, image.row(y));
            std::copy_n(doc.row(y + std::min(pos, stop + extra)) + right, w - right, image.row(y) + right);
        }
        return image;
    };
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (const int start : {0, 49}) {
        const auto orient = [axis](Image image) {
            return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
        };
        const auto expect = [&](int end) { return orient(doc.crop({0, 0, w, h + end})); };
        const auto capture = [&](ScrollStitcher& stitch, int pos) { return stitch.ingest(orient(view(pos))); };
        ScrollStitcher stitch(axis);
        capture(stitch, 0);
        if (start) capture(stitch, start);
        const auto before = stitch.finish();
        if (capture(stitch, jump) != ScrollStep::LostOverlap || stitch.position() != start ||
            !std::ranges::equal(stitch.finish().pixels(), before.pixels()))
            throw std::runtime_error("Wait for two unsettled navigation columns to stop");
        for (int pos : {settled, last}) {
            if (capture(stitch, pos) != ScrollStep::Extended || stitch.position() != pos ||
                !std::ranges::equal(stitch.finish().pixels(), expect(pos).pixels()))
                throw std::runtime_error("Join a divider-free navigation transition at " + std::to_string(pos) +
                                         ", got " + std::to_string(stitch.position()));
        }
        if (!stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), expect(settled).pixels()) ||
            !stitch.undo() || stitch.position() != jump ||
            !std::ranges::equal(stitch.finish().pixels(), expect(jump).pixels()) ||
            !std::ranges::equal(stitch.preview(w, h + jump).image.pixels(), expect(jump).pixels()) ||
            !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), before.pixels()))
            throw std::runtime_error("Undo each movement through a divider-free transition");

        for (int fault = 1; fault <= 8; ++fault) {
            ScrollStitcher damaged(axis, fault == 5 ? h + settled - 1 : 10000);
            capture(damaged, 0);
            if (start) capture(damaged, start);
            const auto baseline = damaged.finish();
            auto middle = view(jump, fault == 1 ? 9 : 0);
            if (fault == 2) middle.row(200)[25] ^= 1;
            if (fault == 3) middle.row(139)[w / 2] ^= 1;
            damaged.ingest(orient(std::move(middle)));
            auto next = view(fault == 8 ? jump : settled);
            if (fault == 4) next.row(226)[right + 13] ^= 1;
            if (fault == 6) next.row(192)[w / 2] ^= 1;
            if (fault == 7) next.row(h - 1)[w - 1] ^= 1;
            const auto result = damaged.ingest(orient(std::move(next)));
            if (damaged.position() != start || (fault == 5 && result != ScrollStep::Limit) ||
                !std::ranges::equal(damaged.finish().pixels(), baseline.pixels()))
                throw std::runtime_error("Never partially commit a disputed navigation transition " + std::to_string(fault));
        }
    }
}

void verify_shaded_navigation() {
    using namespace wsnip;
    constexpr int width = 384, height = 560, jump = 232, last = 406;
    constexpr Rect crop{0, 60, width, 174};
    const auto paper = scroll_fixture::article(width, height + last, 2953);
    const auto view = [&](int offset) {
        auto image = paper.crop({0, offset, width, offset + height});
        scroll_fixture::directories(image, true, false, 0, height, 0);
        for (int y = 0; y < 55; ++y) {
            auto* row = image.row(y);
            for (int x = 0; x < width; ++x)
                row[x] = y > 10 && y < 34 && (x + y) % 19 < 7 ? 0xff375771u : 0xffefefefu;
        }
        if (!offset) return image;
        // The divider appears as the page scrolls. Its translucent shadow
        // extends into the crop, including the top of the directory.
        for (int y = 55; y < 72; ++y) {
            const int shade = y == 55 ? -6 : (75 - y) / 4;
            for (int x = 0; x < width; ++x) image.row(y)[x] -= shade * 0x010101;
        }
        return image;
    };
    // Small movements can leave the top rows unchanged. The rest of
    // the shadow and the moving text still confirm the shorter step.
    const auto prior = view(jump);
    const auto travel = [&](const Image& moved, bool known = true) {
        const auto motion = scroll_detail::measure_motion(prior, moved, crop);
        return scroll_detail::shaded_panel_travel({prior, crop}, moved, motion,
                                                   {known ? 63 : 0, 0}, true);
    };
    auto small = view(jump + 14);
    for (int y = crop.top; y < crop.top + 4; ++y)
        std::copy_n(prior.row(y + 14) + 63, width - 63, small.row(y) + 63);
    if (const auto step = travel(small); !step || step->dy != 14)
        throw std::runtime_error("Find the shadow after a partially unchanged prefix");

    for (bool down : {false, true}) {
        const auto& old = down ? prior : small;
        const auto& now = down ? small : prior;
        const auto motion = scroll_detail::measure_motion(old, now, crop);
        const auto step = scroll_detail::shaded_panel_travel({old, crop}, now, motion, {63, 0}, false);
        if (!step || step->dy != (down ? 14 : -14) || !step->extension.empty() || !step->illustration.empty())
            throw std::runtime_error("Avoid allocating replacement pixels while revisiting a shaded page");
    }

    // A composited text layer may round some strokes up and others down.
    // No isolated change, one-way tint or damage to a flat fill can pass.
    for (int fault = 0; fault <= 5; ++fault) {
        auto moved = view(last);
        int marks = 0;
        for (int y = 94; y < 155; ++y) {
            auto* row = moved.row(y);
            for (int x = 190; x < 235; ++x) {
                if (row[x] == 0xfff7f4e8u || row[x - 1] != 0xfff7f4e8u) continue;
                if (fault != 1 || !marks) row[x] += fault == 2 || marks % 2 ? 1 : -1;
                ++marks;
                break;
            }
        }
        if (marks < 20) throw std::runtime_error("Exercise independent changes across multiple text rows");
        if (fault == 3) moved.row(136)[240] ^= 1;
        if (fault == 4) moved.row(120)[202] ^= 2;
        const auto joined = travel(moved, fault != 5);
        if (bool(joined) != !fault)
            throw std::runtime_error("Unexpected edge rounding at a shaded join " + std::to_string(fault));
        if (!joined) continue;
        for (int i = 0; i < joined->dy; ++i) {
            const int y = crop.bottom + i;
            const auto* original = y < joined->dy + crop.top + crop.height() / 4
                ? prior.row(y) : moved.row(y - joined->dy);
            if (!std::equal(original + 63, original + width, joined->extension.row(i) + 63))
                throw std::runtime_error("Never synthesize an antialiased article pixel");
        }
    }

    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool mirror : {false, true}) {
        const auto orient = [&](Image image) {
            if (mirror) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto expected = [&](int offset) {
            auto image = paper.crop({0, crop.top, width, crop.bottom + offset});
            scroll_fixture::directories(image, true, false, 0, crop.height(), crop.top);
            return orient(std::move(image));
        };
        // Start below the sticky bar. Each prepend should expose the
        // former shadow and leave only the new leading selection shaded.
        const auto from = [&](int start, int stop) {
            auto image = paper.crop({0, start + crop.top, width, stop + crop.bottom});
            scroll_fixture::directories(image, true, false, 0, crop.height(), crop.top);
            const auto first = view(start);
            for (int y = 0; y < crop.height(); ++y)
                std::copy_n(first.row(crop.top + y), width, image.row(y));
            return orient(std::move(image));
        };
        for (bool undo : {false, true}) {
            ScrollStitcher upward(axis);
            const auto step = [&](int y) { return upward.ingest_capture(orient(view(y)), scroll_axes(crop, axis)); };
            step(last);
            const auto verify = [&](int start) {
                const auto wanted = from(start, last);
                if (upward.position() != start - last || !std::ranges::equal(upward.finish().pixels(), wanted.pixels()) ||
                    !std::ranges::equal(upward.preview(width, crop.height() + last - start).image.pixels(),
                                        wanted.pixels()))
                    throw std::runtime_error("Preserve a single shaded leading edge at " + std::to_string(start) +
                                             ", got position " + std::to_string(upward.position()));
            };
            step(jump);
            verify(jump);
            step(0);
            verify(0);
            if (undo) {
                if (!upward.undo()) throw std::runtime_error("Undo a restored leading strip");
                verify(jump);
                if (!upward.undo()) throw std::runtime_error("Undo the first shaded prepend");
                verify(last);
            } else {
                for (int revisit : {jump, last}) {
                    if (step(revisit) != ScrollStep::Revisited || upward.position() != revisit - last ||
                        !std::ranges::equal(upward.finish().pixels(), from(0, last).pixels()))
                        throw std::runtime_error("Travel back through the shadow without extending the canvas");
                }
            }
        }

        for (int fault = 0; fault <= 4; ++fault) {
            ScrollStitcher upward(axis, fault == 4 ? jump + crop.height() - 1 : 10000);
            const auto push = [&](Image frame) {
                return upward.ingest_capture(orient(std::move(frame)), scroll_axes(crop, axis));
            };
            push(view(jump));
            const auto before = upward.finish();
            auto arriving = view(0);
            if (fault == 1) arriving.row(jump + 66)[146] ^= 0x40;
            if (fault == 2) arriving.row(jump + 130)[200] ^= 1;
            if (fault == 3) arriving.row(195)[14] ^= 1;
            const auto result = push(std::move(arriving));
            if (!fault) {
                if (result != ScrollStep::Extended || upward.position() != -jump ||
                    !std::ranges::equal(upward.finish().pixels(), expected(jump).pixels()))
                    throw std::runtime_error("Reveal the original page through a shaded jump");
            } else if (upward.position() || upward.can_undo() || (fault == 4 && result != ScrollStep::Limit) ||
                       !std::ranges::equal(upward.finish().pixels(), before.pixels())) {
                throw std::runtime_error("Reject a damaged shaded prepend or a limit " + std::to_string(fault));
            }
        }
        ScrollStitcher short_steps(axis);
        for (int start : {last, jump, jump - 8, jump - 22, jump - 38, 0}) {
            short_steps.ingest_capture(orient(view(start)), scroll_axes(crop, axis));
            if (short_steps.position() != start - last ||
                !std::ranges::equal(short_steps.finish().pixels(), from(start, last).pixels()))
                throw std::runtime_error("Preserve a single overlapping shadow at " + std::to_string(start) +
                                         ", got position " + std::to_string(short_steps.position()));
        }

        for (int fault = 0; fault <= 5; ++fault) {
            ScrollStitcher scroll(axis, fault == 5 ? jump + crop.height() - 1 : 10000);
            const auto push = [&](Image frame) {
                return scroll.ingest_capture(orient(std::move(frame)), scroll_axes(crop, axis));
            };
            push(view(0));
            auto moved = view(jump);
            if (fault == 1) moved.row(122)[146] ^= 1;
            if (fault == 2) moved.row(67)[165] = 0xff112233u;
            if (fault == 3) moved.row(195)[14] ^= 1;
            if (fault == 4) {
                auto independent = view(jump - 27);
                for (int y = 75; y < height; ++y) std::copy_n(independent.row(y) + 145, 110, moved.row(y) + 145);
            }
            const auto step = push(std::move(moved));
            if (fault) {
                if (scroll.position() || scroll.can_undo() || (fault == 5 && step != ScrollStep::Limit) ||
                    !std::ranges::equal(scroll.finish().pixels(), expected(0).pixels()))
                    throw std::runtime_error("Reject a disputed shaded jump or a limit " + std::to_string(fault));
                continue;
            }
            if (step != ScrollStep::Extended || scroll.position() != jump ||
                !std::ranges::equal(scroll.finish().pixels(), expected(jump).pixels()))
                throw std::runtime_error("Use the unobscured article under the first shadow at " + std::to_string(scroll.position()));
            if (push(view(last)) != ScrollStep::Extended || scroll.position() != last ||
                !std::ranges::equal(scroll.finish().pixels(), expected(last).pixels()) ||
                !std::ranges::equal(scroll.preview(width, crop.height() + last).image.pixels(), expected(last).pixels()) ||
                !scroll.undo() || !std::ranges::equal(scroll.finish().pixels(), expected(jump).pixels()) ||
                !scroll.undo() || !std::ranges::equal(scroll.finish().pixels(), expected(0).pixels()))
                throw std::runtime_error("Continue and undo below a partly shaded navigation bar");
        }
    }
}

void verify_translucent_rule() {
    using namespace wsnip;
    constexpr int width = 384, height = 520, dy = 183, bar = 84;
    const auto paper = scroll_fixture::article(width, height + dy, 1729);
    for (bool bright : {false, true}) {
        auto prior = paper.crop({0, 0, width, height});
        auto after = paper.crop({0, dy, width, height + dy});
        for (int y = 0; y < bar; ++y) {
            if (y >= 10 && y < bar - 16)
                for (int x = width / 4; x < width * 3 / 4; x += 12)
                    prior.row(y)[x + y % 4] = 0xff01204au;
            std::copy_n(prior.row(y), width, after.row(y));
        }
        const uint32_t base = bright ? 0xff000000u : 0xffffffffu;
        const uint32_t border = bright ? 0xff242424u : 0xffdbdbdbu;
        for (int y : {bar, bar + 1}) {
            std::fill_n(prior.row(y + dy), width, base);
            std::fill_n(prior.row(y), width, border);
            std::fill_n(after.row(y), width, border);
            // In the earlier frame one half of the same line ran over
            // a slightly different background.
            std::fill_n(prior.row(y), width / 2, bright ? 0xff2b2b2bu : 0xffd4d4d4u);
        }
        const auto valid = [&](const Image& image) { return scroll_detail::late_header_match(prior, image); };
        const auto matched = valid(after);
        if (!matched || matched->displacement != dy || matched->overlap_top != bar + 2 ||
            matched->incoming_top != bar + 2 || matched->fixed.top)
            throw std::runtime_error("Verify a light or dark rule over the original article");
        for (int fault : {12, bar, bar + 1, bar + 2, 213}) {
            auto changed = after;
            changed.row(fault)[width / 2] ^= 1u;
            if (valid(changed)) throw std::runtime_error("A changed header, rule or body pixel must stop the join");
        }
        // On a wide illustration only the outer ends of the line may
        // have the same background before and after the scroll.
        auto wide = prior;
        for (int y : {bar, bar + 1}) {
            std::fill_n(wide.row(y), width, border);
            std::fill_n(wide.row(y) + 28, width - 56, bright ? 0xff2b2b2bu : 0xffd4d4d4u);
        }
        if (!scroll_detail::late_header_match(wide, after))
            throw std::runtime_error("Verify both ends of the rule over a wide illustration");
        wide.row(bar)[2] ^= 1u;
        if (scroll_detail::late_header_match(wide, after))
            throw std::runtime_error("A disputed outer end cannot establish a narrow border");
        auto uneven = after;
        std::fill_n(uneven.row(bar + 1), width, border ^ 0x010101u);
        if (valid(uneven)) throw std::runtime_error("Do not remove lines with inconsistent opacity");
        for (auto* image : {&prior, &after}) {
            for (int y = 0; y < bar; ++y) std::fill_n(image->row(y), width, base);
        }
        if (valid(after)) throw std::runtime_error("A blank margin is not a pinned heading");
    }
}

void verify_new_header_above_gap() {
    using namespace wsnip;
    constexpr int w = 384, h = 560, bar = 54, jump = 217, end = 415;
    constexpr Rect crop{0, 80, w, 182};
    const auto page = scroll_fixture::article(w, h + end, 923);
    const auto frame = [&](int pos) {
        auto image = page.crop({0, pos, w, h + pos});
        if (pos >= jump) {
            for (int y = 0; y < bar; ++y) for (int x = 0; x < w; ++x)
                image.row(y)[x] = y > 10 && y < bar - 6 && x > 16 && x < 272 && (x + y) % 13 < 4
                    ? 0xff2a304fu : 0xfff1f4f8u;
        }
        return image;
    };
    // Some text pages have a wide blank margin after their last line.
    // The remaining article must still be wide and move on both sides.
    for (int columns : {72, 193, 252}) {
        auto mid = frame(jump), last = frame(end);
        for (int y = bar; y < h; ++y) for (auto* view : {&mid, &last})
            std::fill_n(view->row(y) + columns, w - columns, 0xfff7f4e8u);
        auto motion = scroll_detail::measure_motion(mid, last, crop);
        motion.dy = end - jump;
        motion.spans_article = false;
        motion.touches_selection = true;
        const bool supported = scroll_detail::settled_new_header(mid, last, motion, bar, crop.top);
        if (supported != (columns == 252) ||
            scroll_detail::settled_new_header(mid, last, motion, bar, bar - 1))
            throw std::runtime_error("A narrow animation cannot settle a newly visible header");
    }
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (int fault = 0; fault <= 6; ++fault) {
        const auto orient = [axis](Image image) {
            return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
        };
        ScrollStitcher stitch(axis, fault == 6 ? crop.height() + end - 1 : 10000);
        const auto push = [&](Image image) {
            return stitch.ingest_capture(orient(std::move(image)), scroll_axes(crop, axis));
        };
        push(frame(0));
        const auto first = stitch.finish();
        auto middle = frame(jump);
        if (fault == 1) middle.row(crop.top - 5)[167] ^= 1;
        if (fault == 2) middle.row(261)[195] ^= 1;
        if (push(std::move(middle)) != ScrollStep::LostOverlap || stitch.position() || stitch.can_undo())
            throw std::runtime_error("Wait for the new toolbar to settle before joining the gap");
        auto final = frame(fault == 5 ? jump : end);
        if (fault == 3) final.row(37)[162] ^= 1;
        if (fault == 4) final.row(184)[211] ^= 1;
        const auto result = push(std::move(final));
        if (fault) {
            if (stitch.position() || stitch.can_undo() || (fault == 6 && result != ScrollStep::Limit) ||
                !std::ranges::equal(stitch.finish().pixels(), first.pixels()))
                throw std::runtime_error("Rejected toolbar transition changed the page " + std::to_string(fault));
            continue;
        }
        const auto expected = orient(page.crop({0, crop.top, w, crop.bottom + end}));
        if (result != ScrollStep::Extended || stitch.position() != end ||
            !std::ranges::equal(stitch.finish().pixels(), expected.pixels()) ||
            !std::ranges::equal(stitch.preview(w, crop.height() + end).image.pixels(), expected.pixels()) ||
            !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), first.pixels()))
            throw std::runtime_error("Recover both known moves when the new toolbar stays outside the selection");
    }
}

void verify_margin_rasterization() {
    using namespace wsnip;
    using namespace wsnip::scroll_detail;
    constexpr int w = 448, h = 600, dy = 238;
    constexpr Rect crop{0, 118, w, 234};
    const auto paper = scroll_fixture::article(w, h + dy, 8127);
    auto a = paper.crop({0, 0, w, h});
    auto b = paper.crop({0, dy, w, h + dy});
    // Thin rounded edges in a column of badges rasterize slightly
    // differently. A change touches both sides of the default seam.
    const auto corner = [&](int x, int y) {
        for (int i = -2; i <= 2; ++i) for (int j = -2; j <= 2; ++j) {
            const auto color = i + j < 0 ? 0xff293442u : 0xffe7ecf0u;
            a.row(dy + y + j)[x + i] = b.row(y + j)[x + i] = color;
        }
        a.row(y + dy)[x] = 0xff768698u;
        b.row(y)[x] = 0xff97a0beu;
    };
    for (int y : {38, 112, 120, 184, 280}) for (int x : {327, 375, 417}) corner(x, y);
    auto document = paper.crop({0, crop.top, w, crop.bottom + dy});
    // The clean cut lies after the changes at row 38 and before row 112.
    for (int i = 0; i < document.height(); ++i) {
        const auto y = crop.top + i;
        std::copy_n(y < dy + 80 ? a.row(y) : b.row(y - dy), w, document.row(i));
    }
    for (bool down : {true, false}) for (bool left : {false, true}) {
        const auto mirror = [left](Image pixels) {
            if (left) pixels.flip_horizontal();
            return pixels;
        };
        const auto first = mirror(down ? a : b), second = mirror(down ? b : a);
        const auto motion = measure_motion(first, second, crop);
        const auto step = rasterized_margin_travel({first, crop}, second, motion);
        const auto expected = mirror(document);
        const auto gap = expected.crop({0, crop.height(), w, dy});
        if (!step || step->dy != (down ? dy : -dy) || !std::ranges::equal(step->gap.pixels(), gap.pixels()))
            throw std::runtime_error("Choose an unbroken seam between re-rasterized corners");
        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            const auto orient = [axis](const Image& image) {
                return axis == ScrollAxis::Vertical ? image : transpose(image);
            };
            ScrollStitcher stitch(axis);
            const auto selection = scroll_axes(crop, axis);
            stitch.ingest_capture(orient(first), selection);
            const auto result = stitch.ingest_capture(orient(second), selection);
            if (result != ScrollStep::Extended || stitch.position() != step->dy ||
                !std::ranges::equal(stitch.finish().pixels(), orient(expected).pixels()) ||
                !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), orient(first.crop(crop)).pixels()))
                throw std::runtime_error("Use the original pixels on each side of the clean cut");
        }
    }

    const auto motion = measure_motion(a, b, crop);
    for (int fault = 0; fault < 9; ++fault) {
        auto other = b;
        auto measured = motion;
        if (fault == 0) other.row(195)[197] ^= 1; // Main article.
        if (fault == 1) other.row(184)[327] ^= 0x01000000u;
        if (fault == 2) other.row(112)[375] = 0xffff3030u;
        if (fault == 3) other.row(38)[417] = 0xffefefffu;
        if (fault == 4) other.row(118)[w - 1] ^= 1; // Flat fill.
        if (fault == 5) measured.spans_article = false;
        if (fault == 6) measured.touches_selection = false;
        if (fault == 7) measured.spans_overlap = false;
        if (fault == 8) std::copy_n(a.row(dy + 40), (h - dy - 40) * w, other.row(40));
        if (rasterized_margin_travel({a, crop}, other, measured))
            throw std::runtime_error("Reject an unproven change at the page edge " + std::to_string(fault));
    }
    for (int y : {18, 60, 85, 103}) corner(327, y);
    if (rasterized_margin_travel({a, crop}, b, motion))
        throw std::runtime_error("Wait when no clean cut survives between the two selections");
}

void verify_margin_corners() {
    using namespace wsnip;
    using namespace wsnip::scroll_detail;
    constexpr int w = 384, h = 512, dy = 195;
    constexpr Rect selected{0, 160, w, 264};
    const auto page = scroll_fixture::article(w, h + dy, 812);
    auto a = page.crop({0, 0, w, h});
    auto b = page.crop({0, dy, w, h + dy});
    constexpr Point p{79, 90}, q{224, 110};
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
        // The same rasterized corner, rotated by a quarter turn. Its
        // distinct endpoints prevent a mirror-only match.
        const uint32_t ink = x > 0 && y >= 0 ? 0xff999999u : x == 2 && y == -1 ? 0xff606060u : 0xff181818u;
        for (const Point at : {Point{p.x + x, p.y + y}, Point{q.x - y, q.y + x}}) {
            a.row(at.y + dy)[at.x] = x || y ? ink : 0xff242424u;
            b.row(at.y)[at.x] = x || y ? ink : 0xff252525u;
        }
    }
    for (bool down : {false, true}) {
        const auto& old = down ? a : b;
        const auto& now = down ? b : a;
        const auto motion = measure_motion(old, now, selected);
        const int step = down ? dy : -dy;
        const auto travel = verified_margin_travel({old, selected}, now, motion);
        const auto gap = a.crop({0, selected.bottom, w, selected.top + dy});
        if (!travel || travel->dy != step || !std::ranges::equal(travel->gap.pixels(), gap.pixels()))
            throw std::runtime_error("Use only the verified original pixels around matching corners");
        const int y = down ? p.y : p.y + dy;
        const auto rejected = [&](Rect crop, const Image& sample) {
            return !repeated_margin_edges(old, sample, crop, step);
        };
        if (!rejected({0, y, w, y + 100}, now) || !rejected({0, y + 2, w, y + 102}, now))
            throw std::runtime_error("Keep the selection and its adjacent rows exact");
        for (int fault = 0; fault < 4; ++fault) {
            auto changed = now;
            if (fault == 0) changed.row(y)[p.x] = old.row(y + step)[p.x];
            if (fault == 1) changed.row(y)[p.x + 2] ^= 1u;
            if (fault == 2) changed.row(y)[p.x] = 0xff223322u;
            if (fault == 3) changed.row(y + 80)[p.x] ^= 1u;
            if (!rejected(selected, changed))
                throw std::runtime_error("A single edge, tinted corner or unrelated changed pixel cannot verify a gap");
        }
    }
    // Adjacent points are not separate observations. They may be part
    // of a larger confirmed pair, but must not validate a chain of edits.
    const auto arc = [&](int radius) {
        auto first = page.crop({0, 0, w, h});
        auto last = page.crop({0, dy, w, h + dy});
        for (int y = -2; y <= 2; ++y) for (int x = -10; x <= 10; ++x) {
            auto& old = first.row(65 + dy + y)[100 + x];
            auto& now = last.row(65 + y)[100 + x];
            old = now = y < 0 ? 0xff101010u : 0xff888888u;
            if (!y && std::abs(x) <= radius && std::abs(x) % 2) {
                old = 0xff232323u + 0x10101u * static_cast<uint32_t>(std::abs(x));
                now = old + 0x10101u;
            }
        }
        return repeated_margin_edges(first, last, selected, dy);
    };
    if (arc(1) || !arc(3)) throw std::runtime_error("Only a separately verified pair can cover a small symmetric arc");
}
void verify_widening_article() {
    using namespace wsnip;
    using namespace scroll_detail;
    for (bool right : {false, true}) {
        const scroll_fixture::WideningArticle page{right};
        const auto crop = page.crop;
        const auto old = page.frame(344);
        const auto next = page.frame(424);
        const int x = right ? page.width - page.edge : page.outer;
        for (int fault : {0, 1, 2, 3}) {
            auto original = page.frame(0).crop(crop);
            if (fault == 1) original.row(5)[x + 3] = 0xff555555;
            ScrollPanels panels;
            ContextTravel travel{104, right ? PanelInsets{0, page.edge} : PanelInsets{page.edge, 0}, {}, {}};
            panels.observe_context(Frame(std::move(original)), Frame(page.frame(104).crop(crop)), {}, 0, 104,
                                   {}, travel, {});
            const auto saved = panels.snapshot();
            auto test = next;
            if (fault == 2) test.row(301)[x + 3] ^= 1;
            if (fault == 3) {
                for (int y = 0; y < page.height; ++y)
                    std::copy_n(old.row(y) + x, page.edge - page.outer, test.row(y) + x);
            }
            const Rect band{0, 72, page.width, 372};
            if (panels.wider_article({{old, band}, crop.offset(0, -band.top), 104}, {test, band}, 80))
                throw std::runtime_error("edge-only pixels cannot move a directory boundary");
            panels.reveal_article({old, crop, 104}, test, 80);
            const auto width = [&] {
                auto size = panels.insets(page.width, 104, 104 + crop.height());
                return right ? size.right : size.left;
            };
            if (width() != (fault ? page.edge : page.outer))
                throw std::runtime_error("verify all newly exposed columns before changing the directory");
            if (!fault && panels.replaced_bytes(saved) < page.edge * crop.height() * sizeof(uint32_t))
                throw std::runtime_error("the previous directory is part of the shared undo budget");
            panels.restore(saved);
            if (width() != page.edge) throw std::runtime_error("restore the directory width on undo");
            panels.reveal_article({test, crop, 104}, old, -80);
            if (width() != (fault ? page.edge : page.outer))
                throw std::runtime_error("apply the same directory checks when scrolling up");
        }
        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            const auto orient = [=](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
            const auto selection = scroll_axes(crop, axis);
            ScrollStitcher stitch(axis);
            const auto feed = [&](int pos) {
                stitch.ingest_capture(orient(page.frame(pos)), selection);
                if (stitch.position() != pos)
                    throw std::runtime_error("follow an article that widens beside a menu at " + std::to_string(pos));
            };
            for (int pos : {0, 104, 184, 264, 344}) feed(pos);
            const auto before = stitch.finish();
            feed(424);
            feed(596);
            const auto print = orient(stitch.finish());
            const auto expected = page.expected(0, page.end);
            if (print.bounds() != expected.bounds() || !std::ranges::equal(expected.pixels(), print.pixels()))
                throw std::runtime_error("restore original pixels beside a directory");
            if (!stitch.undo() || !stitch.undo() || !std::ranges::equal(stitch.finish().pixels(), before.pixels()))
                throw std::runtime_error("undo the first wider paragraph together with its new boundary");
        }
    }
}

// An alternating shade on anti-aliased strokes makes adjacent rows
// incomparable. At half a period the two diagonal directions look alike.
void verify_alternating_hatch() {
    using namespace wsnip;
    constexpr int width = 640, height = 512, origin = 500, step = 112, last = 222;
    constexpr Rect crop{0, 208, width, 304};
    const auto page = scroll_fixture::article(width, height + 2 * origin, 7451);
    for (int sign : {-1, 1}) for (int slope : {-1, 1})
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto frame = [&](int position, int top, int bottom) {
            auto image = page.crop({0, origin + position + top, width, origin + position + bottom});
            scroll_fixture::AlternatingHatch::draw(image, top, slope, 76, 20);
            return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
        };
        ScrollStitcher stitch(axis);
        for (int offset : {0, step, last})
            stitch.ingest_capture(frame(sign * offset, 0, height), scroll_axes(crop, axis));
        const auto expected = frame(0, crop.top + std::min(0, sign * last), crop.bottom + std::max(0, sign * last));
        if (stitch.position() != sign * last || !std::ranges::equal(stitch.finish().pixels(), expected.pixels()))
            throw std::runtime_error("preserve both slants and alternating shades through a half-period step");
    }
}
} // namespace

void verify_scroll_gutters() {
    verify_alternating_hatch();
    verify_widening_article();
    verify_stopping_directories();
    verify_shaded_navigation();
    verify_new_header_above_gap();
    verify_margin_rasterization();
    verify_margin_corners();
    verify_translucent_rule();
    verify_late_header();
    verify_physical_fling();
    using namespace wsnip;
    constexpr int width = 320, height = 512, origin = 600;
    constexpr Rect selected{0, 208, width, 304};
    Image paper(width, 1700, 0xfffafafau);
    for (int y = 0; y < paper.height(); ++y) {
        if (y % 19 < 5) continue;
        for (int x = 40; x < width - 40; ++x) {
            const unsigned ink = (static_cast<unsigned>(y) * 1319 + (x / 4) * 957u) * 2654435761u;
            if (ink & (1u << (x % 13))) paper.row(y)[x] = 0xff294050u;
        }
    }
    for (const auto sides : {1, 2, 3}) {
        const auto view = [&](int offset) {
            auto image = paper.crop({0, origin + offset, width, origin + offset + height});
            scroll_fixture::gutters(image, origin + offset, 0, sides & 1, sides & 2);
            return image;
        };
        const auto expected = [&](int first, int last) {
            auto image = paper.crop({0, origin + selected.top + first, width, origin + selected.bottom + last});
            scroll_fixture::gutters(image, origin + selected.top + first, selected.top + first, sides & 1, sides & 2);
            return image;
        };
        const auto check = [](const Image& actual, const Image& expected, int position) {
            if (actual.bounds() != expected.bounds() || !std::equal(actual.pixels().begin(), actual.pixels().end(), expected.pixels().begin()))
                throw std::runtime_error("tiled edge or article changed at position " + std::to_string(position));
        };
        for (const Rect band : {Rect{0, 0, width, height}, Rect{0, 19, width, height - 15}})
        for (const int sign : {-1, 1}) {
            ScrollStitcher stitch;
            int first = 0, last = 0;
            for (const int travel : {0, 138, 152, 306, 316, 150, -7, -164}) {
                const int offset = sign * travel;
                const auto step = stitch.ingest_capture(view(offset), selected, band);
                if (stitch.position() != offset || step == ScrollStep::LostOverlap)
                    throw std::runtime_error("tiled article expected " + std::to_string(offset) + ", got " + std::to_string(stitch.position()));
                first = std::min(first, offset); last = std::max(last, offset);
                check(stitch.finish(), expected(first, last), offset);
            }
            check(stitch.preview(width, 1024).image, expected(first, last), stitch.position());
            if (!stitch.undo() || stitch.position() != -7 * sign || stitch.ingest_capture(view(-150 * sign), selected, band) != ScrollStep::Extended)
                throw std::runtime_error("recover textured margins after undo");
            check(stitch.finish(), expected(std::min(-150 * sign, 316 * sign), std::max(-150 * sign, 316 * sign)), stitch.position());
        }
        for (int x : {width / 2, sides & 1 ? 14 : width - 15, sides & 1 ? 1 : width - 2}) {
            ScrollStitcher damaged;
            damaged.ingest_capture(view(0), selected);
            auto changed = view(138);
            changed.row(selected.bottom + 5 - 138)[x] ^= 0xffu;
            if (damaged.ingest_capture(std::move(changed), selected) != ScrollStep::LostOverlap || damaged.can_undo())
                throw std::runtime_error("a changed pixel in an unconfirmed bridge advanced a textured page");
            check(damaged.finish(), expected(0, 0), 0);
            if (damaged.ingest_capture(view(138), selected) != ScrollStep::Extended) throw std::runtime_error("retry a clear textured frame");
        }
    }
    // A moving rule in whitespace has no unique text inside the selection.
    // Text in the surrounding context corroborates it only when the rule moves.
    const int first = origin + selected.top - 16, last = origin + selected.bottom + 16;
    for (int y = first; y < last; ++y)
        std::fill_n(paper.row(y), width, y >= first + 64 && y < first + 68 ? 0xff567180u : 0xfffafafau);
    const auto sparse = [&](int offset) {
        auto image = paper.crop({0, origin + offset, width, origin + offset + height});
        scroll_fixture::gutters(image, origin + offset, 0);
        return image;
    };
    ScrollStitcher moving;
    moving.ingest_capture(sparse(0), selected);
    if (moving.ingest_capture(sparse(8), selected) != ScrollStep::Extended || moving.position() != 8)
        throw std::runtime_error("short movement across a sparse section");
    ScrollStitcher still;
    auto initial = sparse(0), changed = sparse(8);
    for (int y = selected.top; y < selected.bottom; ++y) std::copy_n(initial.row(y), width, changed.row(y));
    changed.row(selected.top + 12)[width / 2] ^= 0xffu;
    still.ingest_capture(std::move(initial), selected);
    still.ingest_capture(std::move(changed), selected);
    if (still.can_undo()) throw std::runtime_error("surrounding panels cannot move a stationary strip");
}
