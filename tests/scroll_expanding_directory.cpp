#include "core/scroll_stitcher.hpp"
#include "scroll_bounded_directory_fixture.hpp"

#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;
using Page = scroll_fixture::ExpandingDirectoryPage;

void compare(const Image& actual, const Image& expected, int offset, const char* action) {
    const std::string prefix = std::string("Wider fixed side ") + action + " at " + std::to_string(offset);
    if (actual.bounds() != expected.bounds()) throw std::runtime_error(prefix + " extent");
    for (int y = 0; y < actual.height(); ++y) {
        for (int x = 0; x < actual.width(); ++x) {
            if (actual.row(y)[x] != expected.row(y)[x])
                throw std::runtime_error(prefix + " differs at " + std::to_string(x) + "," + std::to_string(y));
        }
    }
}

void run(bool mirrored, ScrollAxis axis, bool prepend) {
    Page page{mirrored};
    const auto orient = [axis, prepend](Image image) {
        if (prepend) {
            std::ranges::reverse(image.pixels());
            image.flip_horizontal();
        }
        return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image);
    };
    ScrollStitcher stitch(axis);
    const auto shot = [&](int pos) {
        auto frame = orient(page.frame(pos));
        const auto bounds = frame.bounds();
        stitch.ingest_capture(std::move(frame), bounds);
        if (stitch.position() != (prepend ? -pos : pos))
            throw std::runtime_error("Wider fixed side did not align at " + std::to_string(pos));
    };
    const auto expected = [&](int pos) {
        auto image = page.expected(0, pos);
        if (prepend) {
            // The always-fixed button strip moves to the first screen.
            // The links that stopped later stay at their original page rows.
            const int width = Page::width - Page::outer, x = mirrored ? 0 : Page::outer;
            const auto head = page.frame(pos);
            for (int y = 0; y < pos; ++y) std::fill_n(image.row(y) + x, width, Page::paper);
            for (int y = 0; y < Page::height; ++y) std::copy_n(head.row(y) + x, width, image.row(pos + y) + x);
        }
        return orient(std::move(image));
    };
    for (int pos : Page::offsets) {
        shot(pos);
        if (pos >= 266) {
            compare(stitch.finish(), expected(pos), pos, "snapshot");
            compare(stitch.preview(Page::width, 2000).image, expected(pos), pos, "preview");
        }
    }
    if (!stitch.undo()) throw std::runtime_error("Wider fixed side cannot undo");
    compare(stitch.finish(), expected(510), 510, "undo");
    shot(Page::end);
    compare(stitch.take_output(), expected(Page::end), Page::end, "export");
}

void repeating_article(bool mirrored) {
    Page page{mirrored, true};
    constexpr int period = 64;
    for (int y = Page::sticky + period; y < page.text.height(); ++y)
        std::copy_n(page.text.row(y - period) + Page::inner, Page::outer - Page::inner, page.text.row(y) + Page::inner);
    ScrollStitcher stitch;
    // Three equal steps make the inner list look stationary. Only the
    // outer controls should be removed when the next step breaks the tie.
    for (int pos : {0, 69, 146, 210, 274, 338, 389, 464}) {
        stitch.ingest(page.frame(pos));
        if (pos >= Page::sticky) compare(stitch.finish(), page.expected(0, pos), pos, "repeating article");
    }
}

void moving_background(bool mirrored, ScrollAxis axis, int period) {
    const scroll_fixture::ShadedDirectoryPage page{mirrored, period};
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    ScrollStitcher stitch(axis);
    for (int pos : page.offsets) {
        auto frame = orient(page.frame(pos));
        const auto bounds = frame.bounds();
        stitch.ingest_capture(std::move(frame), bounds);
        if (pos < 266) continue;
        const auto expected = orient(page.expected(0, pos));
        compare(stitch.finish(), expected, pos, "background");
        compare(stitch.preview(Page::width, 2000).image, expected, pos, "background preview");
    }
    if (!stitch.undo()) throw std::runtime_error("Moving paper cannot undo");
    compare(stitch.finish(), orient(page.expected(0, 510)), 510, "background undo");
    if (period == 8) {
        if (!stitch.undo()) throw std::runtime_error("Moving paper cannot undo twice");
        compare(stitch.finish(), orient(page.expected(0, page.settled)), page.settled, "background second undo");
    }
    const auto append = [&](int pos) {
        auto frame = orient(page.frame(pos));
        const auto bounds = frame.bounds();
        stitch.ingest_capture(std::move(frame), bounds);
    };
    append(page.end);
    compare(stitch.finish(), orient(page.expected(0, page.end)), page.end, "background after undo");
    if (!stitch.undo()) throw std::runtime_error("Moving paper cannot undo a new step");
    append(566);
    compare(stitch.finish(), orient(page.expected(0, 566)), 566, "background different step after undo");
    append(page.end);
    compare(stitch.take_output(), orient(page.expected(0, page.end)), page.end, "background export");
}

template<class Fixture>
void fixed_controls(const Fixture& page, ScrollAxis axis, const char* name) {
    const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
    ScrollStitcher stitch(axis);
    const auto shot = [&](int pos) {
        auto frame = orient(page.frame(pos));
        const auto bounds = frame.bounds();
        if (stitch.ingest_capture(std::move(frame), bounds) == ScrollStep::LostOverlap)
            throw std::runtime_error(std::string("Lost menu in ") + name);
    };
    for (int pos : page.offsets) {
        shot(pos);
        if (pos >= page.offsets[4]) compare(stitch.finish(), orient(page.expected(0, pos)), pos, name);
    }
    if (!stitch.undo()) throw std::runtime_error("Fixed controls cannot undo");
    const int back = page.offsets[page.offsets.size() - 2];
    compare(stitch.finish(), orient(page.expected(0, back)), back, "fixed controls undo");
    shot(page.end);
    const auto result = orient(page.expected(0, page.end));
    compare(stitch.preview(page.width, 2000).image, result, page.end, "fixed controls preview");
    compare(stitch.take_output(), result, page.end, "fixed controls export");
}

void button_boundary() {
    using namespace scroll_detail;
    const scroll_fixture::EdgeButtonPage page{false};
    const Frame a(page.frame(0)), b(page.frame(73));
    ScrollPanels panels;
    const Rect body{0, 0, page.edge, page.height};
    const Rect view{0, 0, page.width, page.height};
    const Rect area{page.edge - 16, page.center - 24, page.edge, page.center + 25};
    panels.observe(a, b, {}, {std::nullopt, PanelGap{page.edge, page.edge}}, 0, 73,
                   view, {0, 0, page.width, page.height + 73}, {}, {});
    if (!panels.retains_button(a.image, b.image, 0, body, area) ||
        panels.retains_button(a.image, b.image, 73, body, area))
        throw std::runtime_error("A tight overlay is retained only at its directory's original position");
    auto moving = b.image;
    for (int y = area.top; y < area.bottom; ++y) moving.row(y)[page.edge - 1] = page.paper;
    if (panels.retains_button(a.image, moving, 0, body, area))
        throw std::runtime_error("Independent article and directory controls do not span the boundary");
}

void links_under_button() {
    using namespace scroll_detail;
    using Menu = scroll_fixture::DriftingMenuPage;
    const Menu page{false, false};
    const auto view = [&](int pos) {
        auto frame = page.frame(pos);
        for (int y = 198; y < 220; ++y) {
            std::fill_n(frame.row(y) + Menu::edge - 4, 18, 0xff2973ccu);
            if (pos >= Menu::settled && y == 211) frame.row(y)[Menu::edge - 4] = 0xff76abdfu;
        }
        return frame;
    };
    const auto body = [](int pos) { return Rect{0, 0, Menu::width, Menu::height + pos}; };
    const auto strip = [&](int pos, int last) {
        return view(pos).crop({0, Menu::height + last - pos, Menu::width, Menu::height});
    };
    // Earlier rows outside the first screen have already been repaired
    // from neighboring frames, leaving a single copy of the button.
    const auto clean = page.expected(0, Menu::stop);
    const Rect lower{0, Menu::height, Menu::width, Menu::height + Menu::stop};
    enum class Case { Connected, BrokenRim, ChangedStrip, MissingHistory };
    for (auto variant : {Case::Connected, Case::BrokenRim, Case::ChangedStrip, Case::MissingHistory}) {
        std::map<int, Image> strips{{0, view(0)}, {lower.top, clean.crop(lower)},
                                    {lower.bottom, strip(Menu::settled, Menu::stop)}};
        if (variant == Case::BrokenRim) strips.at(0).row(206)[Menu::edge - 2] = Menu::paper;
        if (variant == Case::ChangedStrip) strips.at(lower.bottom).row(32)[Menu::links + 12] ^= 0x00110011u;
        if (variant == Case::MissingHistory) strips.erase(lower.top);
        ScrollPanels panels;
        int before = 0;
        for (const int pos : {69, Menu::stop, Menu::settled, Menu::pending, 341}) {
            PanelGaps gaps{};
            const int x = pos > Menu::settled ? Menu::links : Menu::edge;
            if (pos != Menu::settled) gaps[1] = PanelGap{x, x};
            panels.observe(Frame(view(before)), Frame(view(pos)), {}, gaps, before, pos, body(before), body(pos), strips, {});
            before = pos;
        }
        const auto rows = panels.rows(lower.bottom + 32, 0);
        const bool removed = !rows[3].pixels.empty();
        if (removed != (variant == Case::Connected))
            throw std::runtime_error("Remove duplicate links only behind a confirmed button and with full history");
    }
}

void reject_disputed_background() {
    using namespace scroll_detail;
    const scroll_fixture::ShadedDirectoryPage page{false, 8};
    ScrollPanels panels;
    std::map<int, Image> strips{{0, page.frame(0)}};
    int pos = 0;
    for (const int next : {69, 146, 210, 266}) {
        const Frame before(page.frame(pos)), after(page.frame(next));
        const auto gaps = detect_panels(before, after, {}, next - pos);
        panels.observe(before, after, {}, gaps, pos, next,
                       {0, 0, page.width, pos + page.height}, {0, 0, page.width, next + page.height}, strips, {});
        pos = next;
    }
    const auto previous = page.frame(pos), current = page.frame(341);
    const auto accepted = panels.moving_background(previous, current, pos, {}, {});
    if (!accepted || accepted->dy != 75 || !accepted->moving_background)
        throw std::runtime_error("A moving backdrop needs an independent article displacement");
    if (panels.moving_background(previous, current, pos, {}, 74))
        throw std::runtime_error("A moving backdrop cannot contradict the article");
    const auto before = panels.snapshot();
    panels.extend_background(pos + page.height, 341 + page.height);
    if (!panels.background_sides(current, 341, 4096).empty() ||
        !panels.background_sides(current, 340, current.pixels().size_bytes()).empty())
        throw std::runtime_error("Restored columns must fit their budget and match the last verified position");
    const auto saved = panels.background_sides(current, 341, current.pixels().size_bytes());
    if (saved.empty() || saved.width() >= page.width)
        throw std::runtime_error("Keep the verified columns alone when undo reconstructs a viewport");
    const auto after = page.frame(380);
    if (!panels.moving_background(current, after, 341, {}, 39, &saved))
        throw std::runtime_error("Restored columns allow checking a different step");
    auto modified_footer = after;
    std::fill_n(modified_footer.row(249) + 271, 36, 0xff101010u);
    if (panels.moving_background(current, modified_footer, 341, {}, {}, &saved))
        throw std::runtime_error("Do not paint over new text in the footer after undo");
    const auto stale = panels.moving_background(previous, current, pos, {}, {});
    if (stale) throw std::runtime_error("The previous edge must still be active");
    panels.restore(before);
    if (!panels.moving_background(previous, current, pos, {}, 75, &saved))
        throw std::runtime_error("A first shaded step can also resume after undo");
    auto faint = current;
    // This line is lighter than the new background, but darker than the
    // previous one. A check based on the direction of change alone misses it.
    for (int x = 16; x < 20; ++x) faint.row(254)[x] += 0x00040404u;
    if (panels.moving_background(previous, faint, pos, {}, {}))
        throw std::runtime_error("Reject an emerging glyph within the background color range");
    auto alpha = current;
    for (int x = 0; x < page.width; ++x) alpha.row(252)[x] ^= 0x10000000u;
    if (panels.moving_background(previous, alpha, pos, {}, {}))
        throw std::runtime_error("A change in opacity is not a shaded extension");
    for (const Point point : {Point{168, 84}, {286, 247}, {17, 233}, {355, 227}, {5, 230}}) {
        auto modified = current;
        modified.row(point.y)[point.x] ^= 0x00404040u;
        if (panels.moving_background(previous, modified, pos, {}, {}))
            throw std::runtime_error("Reject unrelated text changes, moving controls and damaged margins");
    }
}
}

void verify_expanding_directory() {
    button_boundary();
    links_under_button();
    reject_disputed_background();
    for (bool mirrored : {false, true}) repeating_article(mirrored);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (bool prepend : {false, true}) run(mirrored, axis, prepend);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal})
        for (bool mirrored : {false, true}) for (int period : {1, 8}) moving_background(mirrored, axis, period);
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool mirrored : {false, true}) {
        for (bool hides : {false, true})
            fixed_controls(scroll_fixture::ToolbarMenuPage{mirrored, hides}, axis, "returning toolbar");
        fixed_controls(scroll_fixture::EdgeButtonPage{mirrored}, axis, "button across menu edge");
        for (bool changed : {false, true})
            fixed_controls(scroll_fixture::DriftingMenuPage{mirrored, changed}, axis, "links below a settling menu");
    }
}
