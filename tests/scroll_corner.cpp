#include "core/scroll_stitcher.hpp"
#include "scroll_corner_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using Page = scroll_fixture::CornerNoticePage;

void check(const Image& result, const Image& expected, int pos) {
    const std::string message = "Stationary corner at " + std::to_string(pos);
    if (result.bounds() != expected.bounds()) throw std::runtime_error(message + " extent");
    for (int y = 0; y < result.height(); ++y) for (int x = 0; x < result.width(); ++x)
        if (result.row(y)[x] != expected.row(y)[x])
            throw std::runtime_error(message + " differs at " + std::to_string(x) + "," + std::to_string(y));
}

void scroll_notice(bool mirror, bool prepend, ScrollAxis axis) {
    const Page page{mirror};
    ScrollStitcher stitch(axis);
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    const auto shot = [&](int pos) {
        auto view = orient(page.frame(pos));
        const auto bounds = view.bounds();
        stitch.ingest_capture(std::move(view), bounds);
    };
    const auto expected = [&](int travel) {
        return orient(prepend ? page.expected(page.end - travel, page.end) : page.expected(0, travel));
    };
    for (int travel : page.offsets) {
        shot(prepend ? page.end - travel : travel);
        check(stitch.finish(), expected(travel), travel);
        check(stitch.preview(page.width, 1800).image, expected(travel), travel);
    }
    if (!stitch.undo()) throw std::runtime_error("Cannot restore the previous corner notice");
    check(stitch.finish(), expected(458), 458);
    shot(prepend ? 0 : page.end);
    check(stitch.take_output(), expected(page.end), page.end);
}

void changes_and_revisits() {
    const Page page{};
    ScrollStitcher stitch;
    const auto send = [&](Image frame) {
        const auto bounds = frame.bounds();
        return stitch.ingest_capture(std::move(frame), bounds);
    };
    int last = 0;
    for (const int offset : {0, 69, 151, 227, 162, 245, 320, 246, 319, 396}) {
        send(page.frame(offset));
        if (stitch.position() != offset) throw std::runtime_error("Lost position while revisiting a floating card");
        last = std::max(last, offset);
        check(stitch.finish(), page.expected(0, last), offset);
    }
    auto dismissed = page.frame(last);
    for (int y = page.notice.top; y < page.notice.bottom; ++y)
        std::copy_n(page.text.row(last + y) + page.notice.left, page.notice.width(), dismissed.row(y) + page.notice.left);
    send(std::move(dismissed));
    auto result = page.expected(0, last);
    for (int y = page.notice.top; y < page.notice.bottom; ++y)
        std::copy_n(page.text.row(last + y), page.width, result.row(last + y));
    check(stitch.finish(), result, last);
    if (!stitch.undo()) throw std::runtime_error("A dismissed notice must preserve undo");
    check(stitch.finish(), page.expected(0, 320), 320);
    send(page.frame(396));
    check(stitch.finish(), page.expected(0, 396), 396);
}

void limited_or_hidden() {
    const Page page{};
    const auto bounds = page.frame(0).bounds();
    ScrollStitcher stitch(ScrollAxis::Vertical, page.height + 69);
    stitch.ingest_capture(page.frame(0), bounds);
    if (stitch.ingest_capture(page.frame(227), bounds) != ScrollStep::LostOverlap || stitch.can_undo())
        throw std::runtime_error("A jump behind the notice must not manufacture hidden article rows");
    check(stitch.finish(), page.frame(0), 0);
    stitch.ingest_capture(page.frame(69), bounds);
    check(stitch.finish(), page.expected(0, 69), 69);
    if (stitch.ingest_capture(page.frame(151), bounds) != ScrollStep::Limit)
        throw std::runtime_error("The notice must not bypass the output limit");
    check(stitch.finish(), page.expected(0, 69), 69);
    if (!stitch.undo()) throw std::runtime_error("Cannot undo after the notice hit an output limit");
    check(stitch.finish(), page.frame(0), 0);
}

void changing_title() {
    Page page{};
    for (int y = page.header; y < page.text.height(); ++y) {
        for (int x = 0; x < page.width; ++x)
            page.text.row(y)[x] = 0xff000000u | ((y * 0x9e37u + x * 0xd1b5u) & 0xffffffu);
    }
    const auto bounds = page.frame(0).bounds();
    ScrollStitcher stitch;
    stitch.ingest_capture(page.frame(0), bounds);
    stitch.ingest_capture(page.frame(69), bounds);
    check(stitch.finish(), page.expected(0, 69), 69);
    // An animated title straddles the upper-left corner of the notice.
    // The new capture sees it completely. Keep both halves of the title.
    for (int y = 221; y < 315; ++y) for (int x = 54; x < 316; ++x)
        page.text.row(y)[x] = y % 23 < 10 ? 0xff572343u : 0xffdadbdcu;
    stitch.ingest_capture(page.frame(151), bounds);
    check(stitch.finish(), page.expected(0, 151), 151);
    auto local = page.frame(151);
    const auto moving = page.frame(206);
    for (int y = page.header; y < 166; ++y)
        std::copy_n(moving.row(y), page.width, local.row(y));
    stitch.ingest_capture(std::move(local), bounds);
    check(stitch.finish(), page.expected(0, 151), 151);
}
}

void verify_scroll_corner() {
    limited_or_hidden();
    changing_title();
    changes_and_revisits();
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (bool prepend : {false, true}) scroll_notice(mirrored, prepend, axis);
}
