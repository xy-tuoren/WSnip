#include "core/scroll_gutters.hpp"
#include "core/scroll_stitcher.hpp"
#include "scroll_gutter_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using Page = scroll_fixture::PatternedWindow;

void require(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

void compare(const Image& actual, const Image& expected, int position, const char* label) {
    if (actual.bounds() != expected.bounds())
        throw std::runtime_error(std::string(label) + " wrong extent at " + std::to_string(position));
    for (int y = 0; y < actual.height(); ++y) {
        for (int x = 0; x < actual.width(); ++x) {
            if (actual.row(y)[x] != expected.row(y)[x])
                throw std::runtime_error(std::string(label) + " at " + std::to_string(position) + " differs at " +
                                         std::to_string(x) + "," + std::to_string(y));
        }
    }
}

void verify_rendering(const Page& page, ScrollAxis axis, int sign) {
    const auto orient = [axis](Image pixels) { return axis == ScrollAxis::Vertical ? std::move(pixels) : transpose(pixels); };
    const auto selected = scroll_axes({0, 0, Page::width, Page::height}, axis);
    ScrollStitcher stitch(axis);
    const auto shot = [&](int position) {
        stitch.ingest_capture(orient(page.frame(position)), selected);
        if (stitch.position() != position)
            throw std::runtime_error("patterned article expected " + std::to_string(position) + ", reached " +
                                     std::to_string(stitch.position()) + ", header " + std::to_string(page.header));
    };
    const auto expected = [&](int offset) {
        return orient(page.expected(std::min(0, offset), std::max(0, offset)));
    };
    shot(0);
    for (int offset : Page::offsets) {
        if (!offset) continue;
        shot(sign * offset);
        const auto output = expected(sign * offset);
        compare(stitch.finish(), output, sign * offset, "full patterned window");
        const auto preview = stitch.preview(Page::width, 2000);
        require(!preview.gap_count, "a fixed tile is never a page gap");
        compare(preview.image, output, sign * offset, "preview");
    }
    require(stitch.undo(), "undo a patterned strip");
    compare(stitch.finish(), expected(sign * 250), sign * 250, "undo");
    shot(sign * 313);
    compare(stitch.take_output(), expected(sign * 313), sign * 313, "export");
}

void verify_evidence() {
    using namespace scroll_detail;
    Page page;
    const Frame previous(page.frame(0));
    const auto accepts = [&](Image image, bool first = false) {
        const auto locked = first ? std::nullopt : std::optional(Margins{});
        auto travel = tiled_window_travel(previous, Frame(std::move(image)), locked, 0, first ? 0 : 82, false);
        return travel && travel->travel.dy == 82;
    };
    require(accepts(page.frame(82), true), "both tiled margins support the first article shift");
    for (int y : {100, Page::height - 2}) {
        auto damaged = page.frame(82);
        damaged.row(y)[16] ^= 0x00000001u;
        require(!accepts(std::move(damaged)), "a corrupt tile in the overlap or the added strip cannot be borrowed");
    }
    auto ambiguous = page.frame(82);
    ambiguous.row(128)[Page::columns - 1] ^= 0x00010000u;
    require(!accepts(std::move(ambiguous)), "a shared neighbor color must resolve every border sample");
    auto pixels = page.frame(82);
    pixels.row(141)[118] ^= 0x00010101u;
    require(!accepts(std::move(pixels)), "one disputed pixel is not evidence of a repaint");
    const auto animated = [&](int top) {
        auto sample = page.frame(82);
        for (int y = top; y < top + 18; ++y) std::fill_n(sample.row(y) + 92, 3, 0xffbb3344u);
        return sample;
    };
    require(!accepts(animated(105), true), "an independent animation cannot establish a first shift");
    require(accepts(animated(105)), "a blinking caret in the verified article can stay inside an old strip");
    require(!accepts(animated(Page::height - 90)), "a moving caret at the cut cannot be split");
    auto still = page.frame(0);
    auto scrolled = page.frame(82);
    for (int y = 70; y < 380; ++y) std::copy_n(scrolled.row(y) + 90, 122, still.row(y) + 90);
    require(!accepts(std::move(still)), "an embedded demo cannot move a stationary page");

    ScrollStitcher capped(ScrollAxis::Vertical, Page::height + 81);
    capped.ingest(page.frame(0));
    require(capped.ingest(page.frame(82)) == ScrollStep::Limit && !capped.can_undo(),
            "a tiled extension must fit before any part is accepted");
    compare(capped.take_output(), page.frame(0), 0, "limited patterned page");
}

void verify_selection_only_alignment() {
    Page page;
    page.header = 41;
    ScrollStitcher stitch;
    // Extra rows are only for completing a verified page end. The alignment
    // band, including its fixed toolbar, still equals the selection.
    const Rect selection{0, 30, Page::width, 30 + Page::height};
    for (int position : {0, -82, -166}) {
        Image frame(Page::width, Page::height + 60);
        const auto seen = page.frame(position);
        std::ranges::copy(seen.pixels(), frame.row(selection.top));
        stitch.ingest_capture(std::move(frame), selection, selection);
        compare(stitch.finish(), page.expected(position, 0), position, "prepend with edge-only context");
    }
}

void verify_blank_bands() {
    using namespace scroll_detail;
    Page page;
    page.header = 41;
    constexpr int step = 127;
    // The article has equal strips of whitespace above and below. The
    // hatch and the border shade are identical in screen coordinates.
    for (int pos : {0, -step}) for (int start : {page.header, Page::height - 24})
        for (int y = start; y < start + 24; ++y)
            std::fill_n(page.text.row(Page::origin + pos + y), Page::width, 0xfff7f5eeu);
    const Frame first(page.frame(0)), next(page.frame(-step));
    const auto still = stationary_margins(first, next);
    require(still.top > page.header && still.bottom > 0, "blank bands can resemble two fixed bars");
    const Match article{-step, {page.header, 0}, {}};
    const auto result = tiled_window_travel(first, next, {}, 0, 0, false, &article);
    require(result && result->fixed.top == page.header && !result->fixed.bottom,
            "use the verified article margins when normalizing a first prepend");
    const auto expected = page.expected(-step, 0).crop({0, page.header, Page::width, page.header + step});
    compare(result->travel.extension, expected, -step, "first strip below the toolbar");
}

void verify_card_at_cut(int sign, ScrollAxis axis, bool right) {
    using namespace scroll_detail;
    const scroll_fixture::PatternedSlideshow page{sign, right};
    const int middle = page.middle, end = page.end;
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    const auto old = page.frame(middle);
    const auto next = page.frame(end);
    const auto motion = [&](Image incoming, int prior) {
        return tiled_window_travel(Frame(old), Frame(std::move(incoming)), Margins{}, middle, prior, false);
    };
    require(!motion(next, 0) && !motion(next, -middle), "a changing panel cannot start or reverse scrolling");
    require(!motion(page.frame(end, true), middle), "a blank covering rectangle is not a slide");
    auto disputed = next;
    disputed.row(260)[right ? 96 : 218] ^= 0x00ffffffu;
    require(!motion(std::move(disputed), middle), "a change outside the playing card cannot be repainted");
    auto transparent = next;
    transparent.row(sign > 0 ? 420 : 136)[right ? 218 : 96] ^= 0x01000000u;
    require(!motion(std::move(transparent), middle), "an alpha change inside the picture is still a conflict");
    scroll_fixture::PatternedSlideshow simple{sign, right, false};
    const auto uncaptioned = tiled_window_travel(Frame(simple.frame(middle)), Frame(simple.frame(end)),
                                                 Margins{}, middle, middle, false);
    require(uncaptioned && uncaptioned->travel.illustration.height() == 176, "keep the captionless picture tight");
    // Exact whitespace outside the card is insufficient. The text on
    // this half must independently confirm the page displacement.
    for (int y = 0; y < simple.page.text.height(); ++y)
        std::fill_n(simple.page.text.row(y) + (right ? Page::width / 2 : 0), Page::width / 2, 0xfff7f4e8u);
    require(!tiled_window_travel(Frame(simple.frame(middle)), Frame(simple.frame(end)), Margins{}, middle, middle, false),
            "an independent moving column cannot supply the missing article strokes");
    const auto match = motion(next, middle);
    require(match && match->travel.dy == end - middle && match->travel.illustration.height() == 212,
            "a moving article alongside one changing illustration and caption supplies the cut");
    ScrollStitcher stitch(axis);
    stitch.ingest(orient(page.frame(0)));
    stitch.ingest(orient(old));
    const auto saved = stitch.finish();
    compare(saved, orient(page.expected(std::min(0, middle), std::max(0, middle))), middle, "first slide");
    stitch.ingest(orient(next));
    const auto expected = orient(page.expected(std::min(0, end), std::max(0, end)));
    compare(stitch.finish(), expected, end, "one illustration and caption from a single frame");
    compare(stitch.preview(Page::width, 2000).image, expected, end, "one card in preview");
    require(stitch.undo(), "undo a changing picture at the seam");
    compare(stitch.finish(), saved, middle, "undo restores the earlier slide");
}

void verify_label_at_cut(int sign, ScrollAxis axis) {
    Page page;
    const int middle = sign * 82, end = sign * 174;
    const int cut = middle + (sign > 0 ? Page::height : 0);
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    const auto label = [&](Image image, int position, bool changed) {
        for (int y = cut - 14; y < cut + 14; ++y) {
            if (y < position || y >= position + image.height()) continue;
            auto* row = image.row(y - position);
            for (int x = 94; x < 138; ++x) {
                const bool stroke = (x + y * y) % 6 < 3;
                row[x] = changed != stroke ? 0xff12151au : 0xfffaf7f0u;
            }
        }
        return image;
    };
    auto old = label(page.frame(middle), middle, false);
    auto current = label(page.frame(end), end, true);
    const auto verified = scroll_detail::tiled_window_travel(scroll_detail::Frame(old), scroll_detail::Frame(current),
        scroll_detail::Margins{}, middle, middle, false);
    require(verified && verified->travel.dy == end - middle && verified->travel.illustration.width() == 44 &&
            verified->travel.illustration.height() == 14, "only the cut portion of a changing label needs repair");
    ScrollStitcher stitch(axis);
    stitch.ingest(orient(page.frame(0)));
    stitch.ingest(orient(std::move(old)));
    const auto saved = stitch.finish();
    stitch.ingest(orient(std::move(current)));
    auto full = page.expected(std::min(0, end), std::max(0, end));
    compare(stitch.finish(), orient(label(std::move(full), std::min(0, end), true)), end, "single label phase");
    require(stitch.undo(), "undo a changing label");
    compare(stitch.finish(), saved, middle, "undo restores a partially visible old label");
}
} // namespace

void verify_patterned_window() {
    verify_evidence();
    verify_blank_bands();
    verify_selection_only_alignment();
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        for (int sign : {1, -1}) {
            verify_label_at_cut(sign, axis);
            for (bool right : {false, true}) verify_card_at_cut(sign, axis, right);
        }
    }
    Page page;
    for (int header : {0, 41}) for (bool reverse : {true, false}) {
        page.header = header;
        page.reverse = reverse;
        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
            for (int sign : {1, -1}) verify_rendering(page, axis, sign);
    }
}
