#include "core/scroll_stitcher.hpp"
#include "scroll_footer_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using Page = scroll_fixture::BannerPage;

void check_image(const Image& actual, const Image& expected, int pos) {
    const std::string prefix = "Banner at " + std::to_string(pos);
    if (actual.bounds() != expected.bounds()) throw std::runtime_error(prefix + " has wrong extent");
    for (int y = 0; y < actual.height(); ++y) for (int x = 0; x < actual.width(); ++x)
        if (actual.row(y)[x] != expected.row(y)[x])
            throw std::runtime_error(prefix + " changed pixel " + std::to_string(x) + "," + std::to_string(y));
}

void follow_banner(ScrollAxis axis, bool mirror, bool menu, bool unpin, bool prepend) {
    const Page page(mirror, menu, unpin);
    const auto orient = [axis](Image frame) {
        return axis == ScrollAxis::Vertical ? std::move(frame) : transpose(frame);
    };
    const auto selected = scroll_axes(page.crop, axis);
    ScrollStitcher stitch(axis);
    const auto send = [&](int distance) {
        const int pos = prepend ? page.end - distance : distance;
        stitch.ingest_capture(orient(page.frame(pos)), selected);
    };
    const auto expected = [&](int distance) {
        return orient(page.expected(prepend ? page.end - distance : 0, prepend ? page.end : distance));
    };
    for (int distance : page.offsets) {
        send(distance);
        if (stitch.position() != (prepend ? -distance : distance))
            throw std::runtime_error("Missed the article above a tall banner at " + std::to_string(distance));
        check_image(stitch.finish(), expected(distance), distance);
    }
    if (!stitch.undo()) throw std::runtime_error("Banner undo was lost");
    check_image(stitch.finish(), expected(391), 391);
    send(page.end);
    check_image(stitch.preview(900, 900).image, expected(page.end), page.end);
    check_image(stitch.take_output(), expected(page.end), page.end);
}

void stationary_notice() {
    const Page page(false, false);
    const auto first = page.frame(0);
    ScrollStitcher still;
    still.ingest_capture(first, page.crop);
    auto changed = page.frame(72);
    for (int y = page.crop.top; y < page.edge; ++y)
        std::copy_n(first.row(y), page.width, changed.row(y));
    // A cursor blink and a different pane outside the crop are not a scroll.
    for (int y = page.crop.top + 2; y < page.crop.top + 20; ++y)
        std::fill_n(changed.row(y) + 56, 12, 0xff28587cu);
    still.ingest_capture(std::move(changed), page.crop);
    check_image(still.finish(), first.crop(page.crop), 0);
    still.ingest_capture(page.frame(155), page.crop);
    check_image(still.finish(), page.expected(0, 155), 155);

    ScrollStitcher hidden;
    const Rect blocked{0, page.edge, page.width, page.crop.bottom};
    for (int pos : page.offsets) hidden.ingest_capture(page.frame(pos), blocked);
    check_image(hidden.finish(), first.crop(blocked), 0);
}

void banner_round_trip() {
    const Page page(false, true, true);
    ScrollStitcher stitch;
    for (int pos : page.offsets) stitch.ingest_capture(page.frame(pos), page.crop);
    for (int pos : {370, 302, 254, 183, 106, 37, 0, 72, 155, 232, 310, 391, 449}) {
        stitch.ingest_capture(page.frame(pos), page.crop);
        if (stitch.position() != pos) throw std::runtime_error("Lost the directory on return at " + std::to_string(pos));
        check_image(stitch.finish(), page.expected(0, page.end), pos);
    }
}

void arriving_card(bool mirror) {
    Page page(mirror, true);
    // A card fills what used to be a plain edge. Its first visible
    // strip is only 48 pixels. Do not import extra words above it.
    auto plain = page;
    std::fill(plain.links.pixels().begin(), plain.links.pixels().end(), page.paper);
    page.links = plain.links;
    for (int y = 232; y < page.edge; ++y)
        for (int x = 0; x < page.side - 8; ++x)
            page.links.row(y)[x] = (y % 17 < 12 && x % 5 < 2) ? 0xff9db9a1u : 0xff254236u;
    ScrollStitcher stitch;
    constexpr int start = 72;
    stitch.ingest_capture(plain.frame(0), page.crop);
    for (int pos : {start, 155, 232}) {
        stitch.ingest_capture(page.frame(pos), page.crop);
        if (stitch.position() != pos) throw std::runtime_error("Lost the article when the card appeared at " + std::to_string(pos));
    }
    auto expected = plain.expected(0, 232);
    const auto exposed = page.frame(start);
    const int left = mirror ? 0 : page.width - page.side;
    for (int y = 0; y < page.edge - page.crop.top; ++y)
        std::copy_n(exposed.row(y + page.crop.top) + left, page.side, expected.row(start + y) + left);
    check_image(stitch.finish(), expected, 232);
}

void limit_and_close() {
    const Page page(false, false);
    ScrollStitcher stitch(ScrollAxis::Vertical, page.crop.height() + 72);
    for (int pos : {0, 72}) stitch.ingest_capture(page.frame(pos), page.crop);
    if (stitch.ingest_capture(page.frame(155), page.crop) != ScrollStep::Limit)
        throw std::runtime_error("The banner must count toward the output limit");
    check_image(stitch.finish(), page.expected(0, 72), 72);
    stitch.ingest_capture(page.frame(72), page.crop);
    stitch.ingest_capture(page.article.crop({0, 72, page.width, page.height + 72}), page.crop);
    check_image(stitch.finish(), page.article.crop({0, page.crop.top, page.width, page.crop.bottom + 72}), 72);
    if (!stitch.undo()) throw std::runtime_error("Cannot undo after closing a tall banner");
    check_image(stitch.finish(), page.expected(0, 0), 0);
}
} // namespace

void verify_scroll_banner() {
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool mirror : {false, true}) {
        follow_banner(axis, mirror, false, false, false);
        follow_banner(axis, mirror, false, false, true);
        follow_banner(axis, mirror, true, false, false);
        follow_banner(axis, mirror, true, true, false);
    }
    stationary_notice();
    banner_round_trip();
    for (bool mirror : {false, true}) arriving_card(mirror);
    limit_and_close();
}
