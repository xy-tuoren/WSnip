#include "core/scroll_motion.hpp"
#include "core/scroll_stitcher.hpp"
#include "scroll_article_fixture.hpp"

#include <stdexcept>

namespace {
using namespace wsnip;

void check(bool result, const char* failure) {
    if (!result) throw std::runtime_error(failure);
}

Image texture(int width, int height) {
    Image page(width, height);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        page.row(y)[x] = 0xff000000u | ((x * 76349u + y * 55677u + (x ^ y) * 4787u) & 0xffffffu);
    return page;
}

void competing_directories() {
    constexpr int w = 384, h = 420, dy = 80, slow = 22;
    const auto page = scroll_fixture::article(w, h + dy, 597);
    const auto rail = texture(w, h + dy);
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
        auto page = texture(w, h + step);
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
    const auto page = texture(w, h + step);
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
    auto page = texture(w, h + last);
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
    for (const auto& page : {texture(w, h + delta), scroll_fixture::article(w, h + delta, 738)}) {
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
    auto page = texture(w, h + delta);
    for (int y = 37; y < h + delta; ++y) std::copy_n(page.row(y - 37), w, page.row(y));
    check(!exact_translation(page.crop({0, 0, w, h}), page.crop({0, delta, w, h + delta}), narrow, delta),
          "a repeating list cannot prove a wheel step, even with an exact pixel overlap");
    const Image blank(w, h, 0xffffffff);
    check(!exact_translation(blank, blank, narrow, delta) && !exact_translation(blank, blank, narrow, 0),
          "whitespace alone cannot enable row reuse");
}
} // namespace

void verify_scroll_motion() {
    competing_directories();
    repeated_crop();
    disjoint_crop();
    repeated_viewport();
    steady_steps();
}
