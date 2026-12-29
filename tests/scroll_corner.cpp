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

void split_notice_crop() {
    const scroll_fixture::CornerCrop page{true, 114};
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        const auto box = scroll_axes(page.crop, axis);
        ScrollStitcher stitch(axis);
        for (int pos : page.offsets) {
            if (pos == 151) for (int cut : {88, 139, 207, 375}) {
                auto partial = page.frame(pos);
                const auto old = page.frame(69);
                if (cut < page.height)
                    std::copy_n(old.row(cut), page.width * (page.height - cut), partial.row(cut));
                else for (int y = 0; y < page.height; ++y)
                    std::copy_n(old.row(y) + cut, page.width - cut, partial.row(y) + cut);
                if (!stitch.uncertain_edge_frame(orient(std::move(partial)), box))
                    throw std::runtime_error("Recheck the printed edge of a split notice frame");
            }
            auto image = orient(page.frame(pos));
            if (stitch.uncertain_edge_frame(image, box)) throw std::runtime_error("Do not stall a complete notice frame");
            stitch.observe_capture(std::move(image), box, true);
        }
        check(stitch.finish(), orient(page.expected(0, page.end)), page.end);
    }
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

void cropped_notice(bool mirror, bool prepend, ScrollAxis axis, int top) {
    const scroll_fixture::CornerCrop page{mirror, top};
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    ScrollStitcher stitch(axis);
    const auto region = scroll_axes(page.crop, axis);
    const auto shot = [&](int distance) {
        stitch.ingest_capture(orient(page.frame(prepend ? page.end - distance : distance)), region);
    };
    const auto expected = [&](int distance) {
        return orient(prepend ? page.expected(page.end - distance, page.end) : page.expected(0, distance));
    };
    for (int travel : page.offsets) {
        shot(travel);
        check(stitch.finish(), expected(travel), travel);
    }
    if (!stitch.undo()) throw std::runtime_error("Cannot undo a short selection with a notice");
    check(stitch.finish(), expected(458), 458);
    shot(page.end);
    check(stitch.preview(page.width, 1800).image, expected(page.end), page.end);
    check(stitch.take_output(), expected(page.end), page.end);
}

void stationary_crop() {
    const scroll_fixture::CornerCrop page{false, 78};
    ScrollStitcher stitch;
    stitch.ingest_capture(page.frame(0), page.crop);
    const auto original = page.frame(69);
    stitch.ingest_capture(original, page.crop);
    auto other = page.frame(151);
    // Panes outside the selection scroll. The selected article is
    // stationary apart from one blinking pixel.
    for (int y = page.crop.top; y < page.crop.bottom; ++y)
        std::copy_n(original.row(y), page.width, other.row(y));
    other.row(142)[43] ^= 0xff;
    stitch.ingest_capture(std::move(other), page.crop);
    check(stitch.finish(), page.expected(0, 69), 69);
}

void exposed_corner(bool mirror) {
    const scroll_fixture::CornerCrop page{mirror, 114};
    ScrollStitcher stitch;
    for (int pos : {0, 69, 151, 227}) stitch.ingest_capture(page.frame(pos), page.crop);
    auto clear = page.frame(227);
    for (int y = page.notice.top; y < page.notice.bottom; ++y) {
        auto* line = clear.row(y);
        std::copy_n(page.text.row(227 + y), page.width, line);
        if (mirror) std::reverse(line, line + page.width);
    }
    auto expected = page.text.crop({0, page.crop.top, page.width, page.crop.bottom + 227});
    if (mirror) expected.flip_horizontal();
    stitch.ingest_capture(std::move(clear), page.crop);
    check(stitch.finish(), expected, 227);
    if (!stitch.undo()) throw std::runtime_error("Closing the card must preserve the last accepted scroll");
    check(stitch.finish(), page.expected(0, 151), 151);
    stitch.ingest_capture(page.frame(227), page.crop);
    check(stitch.finish(), page.expected(0, 227), 227);
}

void covered_prepend(bool mirror) {
    const scroll_fixture::CornerCrop page{mirror, 114};
    for (int x : {3, page.width - 3}) {
        ScrollStitcher stitch;
        stitch.ingest_capture(page.frame(151), page.crop);
        stitch.ingest_capture(page.frame(82), page.crop);
        auto changed = page.frame(0);
        changed.row(page.notice.top + 1)[x] ^= 0xff;
        if (stitch.ingest_capture(std::move(changed), page.crop) != ScrollStep::LostOverlap)
            throw std::runtime_error("Mismatched article pixels cannot fill a region hidden by the card");
        check(stitch.finish(), page.expected(82, 151), 82);
        stitch.ingest_capture(page.frame(0), page.crop);
        check(stitch.finish(), page.expected(0, 151), 0);
    }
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
    split_notice_crop();
    stationary_crop();
    for (bool mirror : {false, true}) {
        exposed_corner(mirror);
        covered_prepend(mirror);
    }
    limited_or_hidden();
    changing_title();
    changes_and_revisits();
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (bool prepend : {false, true}) {
            scroll_notice(mirrored, prepend, axis);
            for (int top : {0, 34, 78, 114, 176}) cropped_notice(mirrored, prepend, axis, top);
        }
}
