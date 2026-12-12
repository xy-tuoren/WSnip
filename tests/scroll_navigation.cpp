#include "core/scroll_stitcher.hpp"
#include "scroll_sticky_directory_fixture.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace {
using namespace wsnip;

void insist(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void verify_stopping_menu(bool banner_visible, bool clipped) {
    using Page = scroll_fixture::FirstFlingDirectory;
    constexpr int w = Page::width, edge = Page::edge;
    constexpr int jump = 252, advance = 88, end = jump + advance;
    const int travel = clipped ? 127 : 123;
    constexpr Rect crop{0, 54, w, 150};
    constexpr uint32_t banner = 0xff101519u;
    Page page;
    if (banner_visible) for (int y = 0; y < travel; ++y) std::fill_n(page.page.row(y), edge, banner);
    const auto original = page.frame(0);
    const auto middle = page.frame(jump, travel);
    const auto stopped = page.frame(end, travel);
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        auto orient = [&](Image pixels) {
            if (right) pixels.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(pixels) : std::move(pixels);
        };
        auto feed = [&](ScrollStitcher& stitch, const Image& image) {
            return stitch.ingest_capture(orient(image), scroll_axes(crop, axis));
        };
        const auto verify = [&](ScrollStitcher& stitch, int position) {
            insist(stitch.position() == position, "follow the faster article after the menu stops");
            auto page_rows = page.page.crop({0, crop.top, w, crop.bottom + position});
            // The next label starts at document row 273. Its first four
            // rows alone must not appear when the crop cuts the word.
            for (int y = 273 - crop.top; y < page_rows.height(); ++y)
                std::fill_n(page_rows.row(y), edge, Page::background);
            const auto expected = orient(std::move(page_rows));
            const auto check = [&](const Image& output) {
                insist(expected.bounds() == output.bounds(), "preserve both lengths after a late directory");
                const auto diff = std::ranges::mismatch(expected.pixels(), output.pixels());
                if (diff.in1 != expected.pixels().end()) {
                    const auto index = diff.in1 - expected.pixels().begin();
                    throw std::runtime_error("keep the banner and its pinned menu once at offset " +
                        std::to_string(position) + ", pixel " + std::to_string(index % expected.width()) + "," +
                        std::to_string(index / expected.width()));
                }
            };
            check(stitch.finish());
            check(stitch.preview(w, crop.height() + position).image);
        };
        ScrollStitcher stitch(axis);
        feed(stitch, original);
        feed(stitch, middle);
        insist(!stitch.can_undo(), "a slower directory requires a third frame");
        verify(stitch, 0);
        feed(stitch, stopped);
        verify(stitch, end);
        feed(stitch, page.frame(end + 55, travel));
        verify(stitch, end + 55);
        insist(stitch.undo(), "undo motion past a pinned menu");
        verify(stitch, end);
        insist(stitch.undo(), "undo the pinned menu together with its first two steps");
        verify(stitch, 0);
        ScrollStitcher limited(axis, crop.height() + end - 1);
        feed(limited, original);
        feed(limited, middle);
        feed(limited, stopped);
        verify(limited, 0);
        for (int fault = 0; fault < 6; ++fault) {
            auto a = original, b = middle, c = stopped;
            if (fault == 0) a.row(crop.bottom + 11)[edge / 2] ^= 1u;
            if (fault == 1) b.row(crop.top - 3)[edge - 1] ^= 1u;
            if (fault == 2) c.row(crop.bottom + 6)[edge / 2] ^= 1u;
            if (fault == 3) c = page.frame(end, travel + 25);
            if (fault == 4) b.row(20)[w / 2] ^= 1u;
            if (fault == 5) c.row(crop.top + 9)[w - 11] ^= 1u;
            ScrollStitcher unsafe(axis);
            feed(unsafe, a);
            feed(unsafe, b);
            feed(unsafe, c);
            if (unsafe.can_undo()) throw std::runtime_error("do not bridge damaged menu " + std::to_string(fault));
            verify(unsafe, 0);
        }
    }
}

void verify_margin_in_gap() {
    using Page = scroll_fixture::FirstFlingDirectory;
    constexpr int w = Page::width, h = Page::height, jump = 338, last = jump + 56;
    Page page;
    // Neither selection intersects the overlap. The last article column
    // has enough text only near the top of that shared strip.
    for (int y = jump + h / 5; y < h; ++y) std::fill_n(page.page.row(y) + w - 80, 80, Page::background);
    for (bool damaged : {false, true}) for (int direction : {1, -1}) {
        const int begin = direction > 0 ? 0 : last;
        const int side = direction > 0 ? Page::lag : 0;
        ScrollStitcher stitch;
        stitch.ingest_capture(page.frame(begin), Page::selected);
        auto mid = page.frame(begin + direction * jump, side);
        if (damaged) mid.row(direction > 0 ? 66 : jump + 66)[w / 2] ^= 1u;
        stitch.ingest_capture(std::move(mid), Page::selected);
        insist(!stitch.can_undo(), "wait for a second sighting of the sidebar");
        stitch.ingest_capture(page.frame(begin + direction * last, side), Page::selected);
        if (damaged) {
            insist(!stitch.can_undo(), "the entire shared article must agree between disjoint crops");
            continue;
        }
        insist(stitch.position() == direction * last, "a blank margin cannot hide the other end of the overlap");
        auto output = stitch.finish();
        for (int y = 0; y < output.height(); ++y) {
            const auto* row = page.page.row(Page::selected.top + y);
            insist(std::equal(row + Page::edge, row + w, output.row(y) + Page::edge), "keep the entire gap in order");
        }
    }
}

// The old active row loses the same shaded rectangle and side stripe the
// next row gains. Bold text need not have identical character positions.
struct Menu {
    using Page = scroll_fixture::FirstFlingDirectory;
    Page article;
    static constexpr int w = Page::width, edge = Page::edge, height = 28;
    static constexpr auto paper = Page::background;
    static constexpr auto crop = Page::selected;
    static constexpr int top = crop.top + 13, marker = top - 70;
    static constexpr uint32_t ink = 0xff282828u, fill = 0xffbababau, accent = 0xff235b93u;
    void stripe(Image& image, int y, bool rounded) const {
        for (int row = 3; row < height - 3; ++row)
            std::fill_n(image.row(y + row) + 3, 4, accent);
        image.row(y + 3)[6] = rounded ? 0xff88a4c0u : 0xff88a4c1u;
    }

    Image frame(int offset, bool second, bool separated, bool rounding) const {
        auto image = article.frame(offset, 0);
        for (int y = marker; y < marker + height; ++y) std::fill_n(image.row(y), edge, paper);
        stripe(image, marker, rounding && !second);
        for (int y = crop.top; y < crop.bottom; ++y) std::fill_n(image.row(y), edge, paper);
        for (int i = 0; i < 2; ++i) {
            const auto y = top + i * (height + (separated ? 5 : 0));
            const bool active = second == (i != 0);
            if (active) {
                stripe(image, y, rounding && second);
                for (int row = 0; row < height; ++row) {
                    const int inset = std::max({0, 3 - row, row - height + 4});
                    std::fill(image.row(y + row) + 12 + inset, image.row(y + row) + edge - inset, fill);
                }
            }
            for (int row = 9; row < 18; ++row) {
                auto* pixels = image.row(y + row);
                for (int x = 18; x < (i ? 62 : 72); x += 9) {
                    const int start = x + row % 3 + (active ? 1 : 0);
                    std::fill_n(pixels + start, active ? 5 : 4, ink);
                    pixels[start + (active ? 5 : 4)] = active ? 0xff717171u : 0xff8b8b8bu;
                }
            }
        }
        return image;
    }
};

void verify_menu_highlights() {
    Menu menu;
    using Page = Menu::Page;
    const Rect side{0, 0, menu.edge, Page::height};
    const auto changed = [&](const Image& a, const Image& b) {
        return scroll_detail::link_highlight_changed(a, b, side);
    };
    for (bool separated : {false, true}) for (bool rounded : {false, true}) {
        const auto first = menu.frame(0, false, separated, rounded);
        auto mid = menu.frame(Page::jump, false, separated, rounded);
        const auto last = menu.frame(Page::end, true, separated, rounded);
        insist(changed(mid, last) && changed(last, mid), "verify paired active menu fills and bold labels in both directions");
        const int second = Menu::top + menu.height + (separated ? 5 : 0);
        for (int fault = 0; fault < 13; ++fault) {
            auto bad = last;
            if (fault == 0) bad.row(Menu::marker + 10)[10] ^= 1u;
            if (fault == 1) bad.row(second + 20)[3] ^= 1u;
            if (fault == 2) bad.row(second + 23)[49] = 0xffff0077u;
            if (fault == 3) bad.row(second + 12)[21] = 0xffff0077u;
            if (fault == 4) bad.row(second + 3)[6] ^= 1u;
            if (fault == 5) bad.row(Menu::marker + 3)[6] ^= 1u;
            if (fault == 6) for (int y = 0; y < Menu::height; ++y)
                std::copy_n(mid.row(second + y), menu.edge, bad.row(second + y));
            if (fault == 7) for (int y = 8; y < 20; ++y)
                std::fill_n(bad.row(second + y) + 12, menu.edge - 12, Menu::fill);
            if (fault == 8) bad.row(second + 1)[18] ^= 0xff000000u;
            if (fault == 9) bad.row(second + 12)[18] = 0xff890000u;
            if (fault == 10) bad.row(second + 23)[34] = Menu::ink;
            if (fault == 11) std::fill_n(bad.row(second + 6) + 28, 5, Menu::ink);
            if (fault == 12) bad.row(Menu::top + 5)[22] = 0xff717171u;
            if (changed(mid, bad) || changed(bad, mid))
                throw std::runtime_error("never mistake an unrelated change for a moved highlight " + std::to_string(fault));
        }
        for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
            const auto orient = [&](Image image) {
                if (right) image.flip_horizontal();
                return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
            };
            const auto box = scroll_axes(menu.crop, axis);
            ScrollStitcher stitch(axis);
            stitch.ingest_capture(orient(first), box);
            insist(stitch.ingest_capture(orient(mid), box) == ScrollStep::Extended, "confirm menu before moving highlight");
            const auto saved = stitch.finish();
            auto damaged = last;
            damaged.row(menu.crop.top + 18)[menu.w / 2] ^= 1u;
            insist(stitch.ingest_capture(orient(damaged), box) == ScrollStep::LostOverlap,
                    "a moving menu highlight cannot obscure a broken article join");
            insist(stitch.ingest_capture(orient(last), box) == ScrollStep::Extended && stitch.position() == Page::end,
                    "resume scrolling beyond the current chapter");
            auto expected = menu.article.expected();
            for (int y = 0; y < menu.crop.height(); ++y)
                std::copy_n(first.row(y + menu.crop.top), menu.edge, expected.row(y));
            insist(std::ranges::equal(stitch.finish().pixels(), orient(std::move(expected)).pixels()),
                    "retain the original selection without another active chapter");
            insist(stitch.undo() && std::ranges::equal(saved.pixels(), stitch.finish().pixels()),
                    "undo a heading change without leaving the new highlight behind");
        }
    }
}

// In a short crop an upright stroke can briefly occupy most of a column.
// When the menu comes to rest the same column has a clear background.
void verify_dense_menu_fill() {
    using namespace scroll_detail;
    constexpr int w = 320, h = 104, width = 80, travel = 16, jump = 68;
    constexpr uint32_t paper = 0xfff7f4f0u, ink = 0xff263841u, rule = 0xff909398u;
    for (const bool right : {false, true}) for (const bool proven : {false, true}) {
        const int x = right ? w - width : 0;
        const int boundary = right ? x : width;
        const int side = right ? 1 : 0;
        const auto view = [&](int offset) {
            Image image(w, h, paper);
            for (int y = 0; y < h; ++y) {
                const int line = y + offset;
                auto* row = image.row(y) + x;
                row[width - 2] = rule;
                if (line < 16 || (line >= 26 && line < 48) || (line >= 62 && line < 84)) {
                    std::fill_n(row + 9, 2, ink);
                    row[14 + line % 45] = ink;
                }
            }
            return Frame(std::move(image));
        };
        const auto early = view(0), settled = view(travel);
        ScrollPanels panels;
        PanelGaps gaps{};
        gaps[side] = PanelGap{boundary, boundary, true, proven ? travel : 0};
        const auto body = [](int end) { return Rect{0, 0, w, end + h}; };
        panels.observe(early, settled, {}, gaps, 0, jump, body(0), body(jump), {}, {});
        gaps[side]->tentative = false;
        panels.observe(settled, settled, {}, gaps, jump, jump * 2, body(jump), body(jump * 2), {}, {});
        for (int y = 0; y < h + 2 * jump; ++y) {
            const auto row = panels.rows(y, 0)[side];
            insist(row.x == x && row.pixels.size() == width, "retain the same width after a menu sticks");
            for (int i = 0; i < width; ++i) {
                const auto expected = y < h ? early.image.row(y)[x + i] :
                    y < h + travel ? settled.image.row(y - travel)[x + i] : i == width - 2 ? rule : paper;
                insist(row.pixels[i] == expected, "the original menu must end without a vertical text streak");
            }
        }
    }
}
} // namespace

void verify_scroll_navigation() {
    for (bool banner : {false, true}) for (bool clipped : {false, true}) verify_stopping_menu(banner, clipped);
    verify_margin_in_gap();
    verify_menu_highlights();
    verify_dense_menu_fill();
}
