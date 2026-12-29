#include "core/scroll_stitcher.hpp"
#include "scroll_sticky_directory_fixture.hpp"
#include "scroll_footer_fixture.hpp"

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

struct FixedFooterMenu {
    static constexpr int w = 320, h = 560, edge = 80, divider = 510;
    static constexpr int start = 445, pinned = 245, stop = 124, end = 504;
    static constexpr Rect crop{0, 432, w, 552};
    static constexpr uint32_t paper = 0xfff0f1f4u, ink = 0xff2f3839u;
    Image page{w, h + end, paper};
    FixedFooterMenu() {
        for (int y = 0; y < page.height(); ++y) {
            for (int x = edge; x < w; ++x)
                page.row(y)[x] = 0xff000000u | ((0x12a445u * y + 0x21637u * x) & 0xffffffu);
            if (y >= 478 || y % 20 > 5) continue;
            for (int x = 8; x < edge; ++x)
                page.row(y)[x] = 0xff000000u | ((0x5345u * y + 0x1451u * x) & 0xffffffu);
        }
    }

    Image frame(int position) const {
        auto image = page.crop({0, position, w, position + h});
        const int side = std::min(position, stop);
        for (int y = 0; y < divider; ++y) std::copy_n(page.row(y + side), edge, image.row(y));
        for (int y = divider; y < h; ++y) {
            auto* row = image.row(y);
            std::fill_n(row, edge, paper);
            if (y < divider + 2) std::fill_n(row + 4, edge - 8, ink);
            if (y >= divider + 12 && y < divider + 24)
                for (int x = 10; x < edge - 12; x += 7) std::fill_n(row + x + y % 3, 4, ink);
        }
        return image;
    }
};

void verify_menu_footer() {
    const FixedFooterMenu page;
    for (const auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool right : {false, true}) {
        const auto orient = [&](Image image) {
            if (right) image.flip_horizontal();
            return axis == ScrollAxis::Horizontal ? transpose(image) : std::move(image);
        };
        const auto box = scroll_axes(page.crop, axis);
        ScrollStitcher stitch(axis);
        auto feed = [&](int pos) {
            stitch.ingest_capture(orient(page.frame(pos)), box);
            if (stitch.position() != pos - page.start) throw std::runtime_error(
                "keep a fixed menu footer while the menu moves above it at " + std::to_string(pos));
        };
        const auto check = [&](ScrollStitcher& active, int top, int bottom) {
            auto wanted = page.page.crop({0, page.crop.top + top, page.w, page.crop.bottom + bottom});
            const auto first = page.frame(top);
            for (int y = 0; y < wanted.height(); ++y) {
                if (y < page.crop.height()) std::copy_n(first.row(page.crop.top + y), page.edge, wanted.row(y));
                else std::fill_n(wanted.row(y), page.edge, page.paper);
            }
            const auto expected = orient(std::move(wanted));
            const auto output = active.finish();
            insist(expected.bounds() == output.bounds(), "preserve the full span beside a fixed menu footer");
            const auto diff = std::ranges::mismatch(expected.pixels(), output.pixels());
            if (diff.in1 != expected.pixels().end()) {
                const auto n = diff.in1 - expected.pixels().begin();
                throw std::runtime_error("keep the highest menu and footer once from " + std::to_string(top) +
                    " to " + std::to_string(bottom) + " at " + std::to_string(n % expected.width()) + "," +
                    std::to_string(n / expected.width()));
            }
            insist(std::ranges::equal(expected.pixels(), active.preview(page.w, bottom - top + page.crop.height()).image.pixels()),
                    "preview and export use the same unpinned menu");
        };
        feed(page.start);
        feed(page.pinned);
        check(stitch, page.pinned, page.start);
        feed(100);
        feed(35);
        check(stitch, 35, page.start);
        feed(0);
        check(stitch, 0, page.start);
        insist(stitch.undo(), "undo a menu release above a stationary footer");
        check(stitch, 35, page.start);
        feed(0);
        feed(216);
        feed(page.start);
        feed(page.end);
        check(stitch, 0, page.end);
        ScrollStitcher forward(axis);
        for (int pos : {0, 26, 52, 78, 104, 130, 156, 216, 256}) {
            forward.ingest_capture(orient(page.frame(pos)), box);
            insist(forward.position() == pos, "track an early menu through repeated short steps");
            check(forward, 0, pos);
        }
        insist(forward.undo(), "undo the final short step beside a stationary footer");
        check(forward, 0, 216);
    }
}

void verify_footer_evidence() {
    using namespace scroll_detail;
    const FixedFooterMenu page;
    for (int fault = 0; fault < 9; ++fault) {
        auto before = page.frame(0);
        constexpr int step = 26;
        auto after = page.frame(step);
        if (fault == 1) after.row(14)[page.edge + 7] ^= 1u;
        if (fault == 2) after.row(102)[21] ^= 1u;
        if (fault == 3) after.row(page.divider + 12)[27] ^= 1u;
        if (fault == 4) before.row(page.divider - 1)[21] ^= 1u;
        if (fault == 5) after.row(page.divider - 2)[18] ^= 1u;
        if (fault == 6) {
            const auto other = page.frame(step - 9);
            for (int y = 0; y < page.divider; ++y)
                std::copy_n(other.row(y), page.edge, after.row(y));
        }
        if (fault == 7) after.row(page.divider + 3)[page.w - 1] ^= 1u;
        if (fault == 8) for (auto* image : {&before, &after})
            for (int y = page.divider + 2; y < page.h; ++y) std::fill_n(image->row(y), page.edge, page.paper);
        const auto travel = ScrollPanels{}.fixed_menu_footer({before, page.crop, 0}, after, step);
        if (travel.has_value() != (fault == 0))
            throw std::runtime_error("the first step must independently verify the fixed controls " + std::to_string(fault));
    }
    constexpr int dy = 100 - page.pinned;
    for (int fault = 0; fault < 12; ++fault) {
        auto stored = page.frame(page.start);
        auto before = page.frame(page.pinned);
        auto now = page.frame(100);
        if (fault == 1) now.row(-dy + 22)[page.w / 2] ^= 1u;
        if (fault == 2) now.row(page.h - 1)[page.edge + 3] ^= 1u;
        if (fault == 3) before.row(page.divider - 6)[9] ^= 1u;
        if (fault == 4) now.row(page.divider + 19)[26] ^= 1u;
        if (fault == 5) stored.row(page.divider + 22)[23] ^= 1u;
        if (fault == 6) now.row(263)[51] ^= 1u;
        if (fault == 7) before.row(231)[17] ^= 1u;
        if (fault == 8 || fault == 9) {
            const int top = fault == 8 ? page.divider : page.divider + 2;
            const int end = fault == 8 ? page.divider + 2 : page.h;
            for (auto* image : {&stored, &before, &now})
                for (int y = top; y < end; ++y) std::fill_n(image->row(y), page.edge, page.paper);
        }
        if (fault == 10) for (int y = 0; y < page.divider; ++y)
            std::copy_n(before.row(y), page.edge, now.row(y));
        ScrollPanels panels;
        ContextTravel confirmed{page.pinned - page.start, {page.edge, 0}, {}, {}};
        if (fault != 11)
            panels.observe_context(Frame(stored.crop(page.crop)), Frame(before.crop(page.crop)), {},
                                   page.start, page.pinned, page.pinned, confirmed, {});
        const auto travel = panels.fixed_menu_footer({before, page.crop, page.pinned}, now, dy);
        if (travel.has_value() != (fault == 0))
            throw std::runtime_error("require independent motion and intact footer evidence " + std::to_string(fault));
    }
}

void verify_fling_past_outer_bar() {
    using namespace scroll_detail;
    constexpr int width = 400, height = 800, side = 80, bottom = 666, jump = 513, end = jump + 36;
    const auto text = scroll_fixture::wrapped_text(width, height + end, 6723);
    const auto directory = scroll_fixture::wrapped_text(width, height, 599);
    const auto frame = [&](int offset, bool above) {
        auto image = text.crop({0, offset, width, height + offset});
        for (int y = 0; y < height; ++y) {
            const int index = above ? height - y - 1 : y;
            if (index < bottom) {
                std::copy_n(directory.row(y), side, image.row(y));
                std::copy_n(directory.row(y) + width - side, side, image.row(y) + width - side);
            } else if (index < bottom + 2) std::fill_n(image.row(y), width, 0xffaaaaaa);
            else std::copy_n(directory.row(y), width, image.row(y));
        }
        return image;
    };
    for (bool above : {false, true}) for (int sign : {1, -1}) {
        const Rect box = above ? Rect{0, 608, width, 728} : Rect{0, 72, width, 192};
        const int origin = sign > 0 ? 0 : end;
        const auto at = [&](int distance) { return frame(origin + sign * distance, above); };
        const auto old = at(36), next = at(end);
        const auto motion = measure_motion(old, next, box);
        const ContextView prior{old, box, 36 * sign};
        const PanelInsets sides{side, side};
        insist(motion.dy == jump * sign && motion.spans_article && !motion.spans_overlap,
               "a fixed outer bar covers part of the apparent overlap");
        const auto travel = past_outer_bar(prior, next, motion, sides);
        insist(travel && travel->gap.height() == jump - box.height(), "remeasure the article above or below its fixed bar");
        for (int x : {side - 1, width / 2, width - side}) {
            auto changed = next;
            const int y = (above ? height - bottom : 0) + (sign < 0 ? jump : 0) + 70;
            changed.row(y)[x] ^= 0x00808080;
            insist(!past_outer_bar(prior, changed, motion, sides), "one wrong pixel in either directory or body vetoes the jump");
        }
        auto wrong = motion;
        wrong.dy = sign * (jump - 1);
        insist(!past_outer_bar(prior, next, wrong, sides) &&
               !past_outer_bar(prior, next, motion, {side, 0}), "require both known panels and the same step");

        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            ScrollStitcher stitch(axis);
            const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
            const auto feed = [&](int d) { return stitch.ingest_capture(orient(at(d)), scroll_axes(box, axis)); };
            for (int d : {0, 18, 36}) feed(d);
            const auto before = stitch.finish();
            insist(feed(end) == ScrollStep::Extended && stitch.position() == sign * end,
                   "recover a fast movement between the confirmed directories");
            const auto result = orient(stitch.finish());
            insist(result.height() == box.height() + end, "never add the outer bar to a short crop");
            for (int y = 0; y < result.height(); ++y) {
                const auto* source = text.row(box.top + y);
                insist(std::equal(source + side, source + width - side, result.row(y) + side),
                       "keep every article pixel through the gap");
            }
            insist(stitch.undo() && std::ranges::equal(stitch.finish().pixels(), before.pixels()), "undo the outer bar jump");
        }
    }
}

void verify_outside_directory_stroke() {
    using namespace scroll_detail;
    constexpr int w = 480, h = 480, x = 95, jump = 156;
    constexpr Rect crop{0, 380, w, 460};
    constexpr uint32_t paper = 0xfff7f4e8;
    const auto text = scroll_fixture::wrapped_text(w, h + jump, 6781);
    const auto menu = scroll_fixture::wrapped_text(80, h, 941);
    for (bool right : {false, true}) for (int sign : {1, -1}) for (int fault : {0, 1, 2, 3, 4}) {
        auto upper = text.crop({0, 0, w, h});
        auto lower = text.crop({0, jump, w, h + jump});
        for (auto* view : {&upper, &lower}) for (int y = 0; y < h; ++y) {
            auto* row = view->row(y);
            std::fill_n(row, x + 1, paper);
            if (y % 24 < 12) std::copy_n(menu.row(y), 80, row);
        }
        // The article starts one column earlier just above the shared
        // region. That narrow stroke will reach this crop on a later turn.
        for (int y : {43, 44, 45}) {
            upper.row(y)[x] = 0xfff3f0e4;
            upper.row(y)[x + 1] = fault == 1 ? paper : 0xff333333;
            lower.row(y)[x + 1] = paper;
        }
        if (fault == 2) upper.row(jump + 5)[x] ^= 1;
        if (fault == 3) for (auto* view : {&upper, &lower}) view->row(crop.top + 5)[x] = 0xff333333;
        if (fault == 4) upper.row(44)[x] = upper.row(45)[x] = paper;
        if (right) { upper.flip_horizontal(); lower.flip_horizontal(); }
        const auto& a = sign > 0 ? upper : lower;
        const auto& b = sign > 0 ? lower : upper;
        const auto motion = measure_motion(a, b, crop);
        insist(motion.dy == sign * jump && motion.touches_selection && motion.spans_article && motion.spans_overlap,
               "both parts of the article support the measured fling");
        const auto travel = measured_travel({a, crop, 0}, b, motion, {}, {});
        if (!travel || (right ? travel->panels.right : travel->panels.left) != x + (fault != 0))
            throw std::runtime_error("preserve an independently verified stroke just outside the crop, case " +
                                     std::to_string(fault) + ", width " +
                                     std::to_string(travel ? (right ? travel->panels.right : travel->panels.left) : -1));
        if (fault || sign > 0) continue;
        // Scroll the same narrow lettering into the crop. Check the
        // planner's result at the export and preview boundaries too.
        constexpr int second = 340;
        auto earlier = scroll_fixture::wrapped_text(w, h, 901);
        if (right) earlier.flip_horizontal();
        for (int y = 0; y < h; ++y) {
            if (y >= second) std::copy_n(upper.row(y - second), w, earlier.row(y));
            const int edge = right ? w - x : 0;
            std::copy_n(upper.row(y) + edge, x, earlier.row(y) + edge);
        }
        ScrollStitcher stitch;
        stitch.ingest_capture(lower, crop);
        insist(stitch.ingest_capture(upper, crop) == ScrollStep::Extended, "join across the empty directory margin");
        const auto prior = stitch.finish();
        insist(stitch.ingest_capture(earlier, crop) == ScrollStep::Extended && stitch.position() == -jump - second,
               "move the visible edge of an antialiased letter into the selected strip");
        const auto visible = right ? w - 1 - x : x;
        const auto output = stitch.finish();
        const auto preview = stitch.preview(w, crop.height() + jump + second);
        for (int y : {3, 4, 5})
            insist(output.row(y)[visible] == 0xfff3f0e4 && preview.image.row(y)[visible] == 0xfff3f0e4,
                   "never cover a newly visible article stroke with the menu background");
        insist(stitch.undo() && std::ranges::equal(prior.pixels(), stitch.finish().pixels()),
               "undo to the original directory and visible article");
    }
}

void verify_long_rebound() {
    using Check = ScrollStitcher::EdgeCheck;
    constexpr int w = 144, h = 420;
    constexpr Rect bounds{0, 0, w, h};
    const auto page = scroll_fixture::wrapped_text(w, 1060, 1652);
    for (bool drop : {false, true}) {
        ScrollStitcher stitch;
        const auto feed = [&](int offset) { return stitch.ingest_capture(page.crop(bounds.offset(0, offset)), bounds); };
        feed(0);
        for (int offset = 24; offset <= 120; offset += 24) feed(offset);
        insist(stitch.position() == 120 && stitch.begin_edge_push(ScrollEdge::End), "start a long touchpad gesture");
        for (int y = 121; y <= 245; ++y) {
            insist(feed(y) == ScrollStep::Extended && stitch.position() == y, "track the individual rebound pixels");
            if (y % 30 == 0) insist(stitch.renew_edge_push(ScrollEdge::End), "repeat the detent without evicting undo");
        }
        if (drop) {
            stitch.cancel_edge_push();
            int count = 0;
            while (stitch.undo()) ++count;
            insist(count == 100, "a cancelled gesture keeps the normal undo limit");
        } else {
            feed(120);
            insist(stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Reached,
                   "a long string of fine steps returns to the edge");
            for (int offset = 96; offset >= 0; offset -= 24) {
                insist(stitch.undo() && stitch.position() == offset && stitch.content_length() == h + offset,
                       "temporary one-pixel stretches must not evict pre-gesture history");
                const auto expected = page.crop({0, 0, w, h + offset});
                insist(std::ranges::equal(stitch.finish().pixels(), expected.pixels()), "keep original pre-gesture pixels");
            }
            insist(!stitch.undo(), "no extra history after discarding rebound rows");
        }
    }
}

void verify_full_window_edges() {
    using Page = scroll_fixture::LateFooterPage;
    using Check = ScrollStitcher::EdgeCheck;
    const auto same = [](const Image& a, const Image& b) {
        return a.bounds() == b.bounds() && std::ranges::equal(a.pixels(), b.pixels());
    };
    for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) for (bool menus : {false, true}) {
        const Page page{true, menus};
        const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
        const auto rect = scroll_axes({0, 0, page.w, page.h}, axis);
        const auto feed = [&](ScrollStitcher& s, int pos) {
            return s.observe_capture(orient(page.frame(pos, pos >= page.first)), rect, true);
        };
        const auto warm = [&](ScrollStitcher& s) {
            feed(s, 0);
            insist(!s.begin_edge_push(ScrollEdge::End), "do not infer an end from a single whole-window capture");
            for (int pos : {96, page.before, page.first, 408, 451}) feed(s, pos);
            insist(s.position() == 451 && s.begin_edge_push(ScrollEdge::End), "initial whole-view edge push");
        };
        for (int settled : {451, 479, 512}) {
            ScrollStitcher stitch(axis);
            warm(stitch);
            for (int pos : {512, 537, 552}) feed(stitch, pos);
            insist(!stitch.edge_return_pending() && stitch.check_edge_push() == Check::Waiting && stitch.check_edge_push() == Check::Waiting,
                   "a pause after real scroll progress is not a rebound");
            feed(stitch, settled);
            insist(stitch.edge_return_pending() == (settled == 451),
                   "only a full return to the pre-gesture edge can start the export check immediately");
            if (stitch.check_edge_push() != Check::Waiting || stitch.edge_return_pending() ||
                stitch.check_edge_push() != Check::Reached)
                throw std::runtime_error("settle at " + std::to_string(settled) + " after returning to " +
                    std::to_string(stitch.position()) + " with menus " + std::to_string(menus));
            const auto expected = orient(page.expected(settled, true));
            const auto result = stitch.finish();
            if (stitch.position() != settled || !same(result, expected) ||
                !same(stitch.preview(page.w, page.h + settled).image, expected)) {
                auto mismatch = std::ranges::mismatch(result.pixels(), expected.pixels());
                throw std::runtime_error("settled shadow at " + std::to_string(settled) +
                    ", first differing pixel " + std::to_string(mismatch.in1 - result.pixels().begin()));
            }
            const int next = settled + 12;
            insist(feed(stitch, next) == ScrollStep::Extended && !stitch.reached_edge() &&
                   same(stitch.finish(), orient(page.expected(next, true))),
                   "a small update past the settled edge reveals new article rows");
            insist(stitch.undo() && same(stitch.finish(), expected), "undo the new article after a rebound");
            const int prior = settled == 451 ? 408 : 451;
            insist(stitch.undo() && same(stitch.finish(), orient(page.expected(prior, true))),
                   "undo skips every fully discarded stretch");
        }
        for (int peak : {520, 532, 544}) {
            ScrollStitcher repeated(axis);
            warm(repeated);
            feed(repeated, 512);
            insist(repeated.renew_edge_push(ScrollEdge::End), "rearm at the real page end");
            for (int pos : {520, 532, 544}) {
                feed(repeated, pos);
                if (pos <= peak)
                    insist(repeated.renew_edge_push(ScrollEdge::End), "another detent during a stalled stretch");
            }
            for (int pos : {538, 526, 516}) {
                feed(repeated, pos);
                insist(!repeated.edge_return_pending() && repeated.check_edge_push() == Check::Waiting,
                       "an intermediate retreat must not invalidate the original page end");
            }
            feed(repeated, 512);
            insist(repeated.edge_return_pending() && repeated.check_edge_push() == Check::Waiting &&
                   repeated.check_edge_push() == Check::Reached && same(repeated.finish(), orient(page.expected(512, true))),
                   "discard every pull-past row on the verified return after multiple detents");
            insist(repeated.undo() && same(repeated.finish(), orient(page.expected(451, true))),
                   "keep the last real undo step after a stretched page was rearmed");
        }
        for (bool fresh : {false, true}) {
            ScrollStitcher reversal(axis);
            warm(reversal);
            feed(reversal, 512);
            insist(fresh ? reversal.begin_edge_push(ScrollEdge::End) : reversal.renew_edge_push(ScrollEdge::End),
                   "distinguish a new gesture from a repeated detent");
            feed(reversal, 532);
            feed(reversal, fresh ? 451 : 485);
            insist(!reversal.edge_return_pending(), "only a known edge within the current gesture is a full return");
            if (!fresh) insist(reversal.check_edge_push() == Check::Waiting, "allow a return to continue past a pause");
            insist(reversal.check_edge_push() == Check::Stale && !reversal.reached_edge() &&
                   same(reversal.finish(), orient(page.expected(532, true))),
                   "never trim a normal reversal past the mark in a fresh gesture or between prior marks");
        }
        ScrollStitcher moving(axis);
        warm(moving);
        for (int pos : {476, 512, 451}) feed(moving, pos);
        insist(moving.edge_return_pending() && moving.check_edge_push() == Check::Waiting,
               "returning once does not trim the captured stretch");
        feed(moving, 463);
        insist(!moving.edge_return_pending() && moving.check_edge_push() == Check::Waiting && !moving.reached_edge(),
               "a fresh movement invalidates the first export observation");
        feed(moving, 451);
        insist(moving.edge_return_pending() && moving.check_edge_push() == Check::Waiting &&
               moving.check_edge_push() == Check::Reached && same(moving.finish(), orient(page.expected(451, true))),
               "a second full return must settle again before the footer can be trimmed");
        ScrollStitcher automatic(axis);
        warm(automatic);
        automatic.cancel_edge_push();
        const auto mark = automatic.edge_mark(ScrollEdge::End);
        insist(mark && automatic.confirm_edge(*mark) && !automatic.confirm_edge(*mark) &&
               same(automatic.finish(), orient(page.expected(451, true))),
               "automatic whole-view confirmation cannot add outside pixels");
        ScrollStitcher resized(axis);
        warm(resized);
        const auto old = resized.edge_mark(ScrollEdge::End);
        Image larger(page.w, page.h + 24, page.paper);
        const auto view = page.frame(451, true);
        std::copy(view.pixels().begin(), view.pixels().end(), larger.row(12));
        resized.ingest_capture(orient(std::move(larger)), scroll_axes({0, 12, page.w, page.h + 12}, axis));
        insist(old && !resized.confirm_edge(*old) && resized.check_edge_push() == Check::Stale,
               "switching to expanded context cancels the whole-view edge check");
        ScrollStitcher farther(axis);
        warm(farther);
        for (int pos : {512, 592, 671}) feed(farther, pos);
        insist(farther.position() == 671 && farther.check_edge_push() == Check::Stale,
               "real progress beyond one third of the viewport cancels a pending rebound");
    }
}

void verify_late_footer() {
    using Page = scroll_fixture::LateFooterPage;
    const auto equal = [](const Image& a, const Image& b) {
        return a.bounds() == b.bounds() && std::ranges::equal(a.pixels(), b.pixels());
    };
    for (bool shadow : {false, true}) for (bool menus : {false, true}) {
        const Page page{shadow, menus};
        for (auto axis : {ScrollAxis::Vertical, ScrollAxis::Horizontal}) {
            ScrollStitcher stitch(axis);
            const auto orient = [axis](Image image) { return axis == ScrollAxis::Vertical ? std::move(image) : transpose(image); };
            std::vector<int> stops;
            const auto verify = [&](int pos) {
                const bool visible = pos >= Page::first && pos < 550;
                const auto expected = orient(page.expected(pos, visible));
                insist(stitch.position() == pos && equal(stitch.finish(), expected),
                       "preserve all article and menu pixels around a late footer");
                insist(equal(stitch.preview(Page::w, Page::h + pos).image, expected),
                       "preview the latest shadow and a single footer");
            };
            for (int pos : {0, 96, Page::before, Page::first, 408, 451, 512, 567, 632}) {
                const bool visible = pos >= Page::first && pos < 550;
                const auto step = stitch.ingest(orient(page.frame(pos, visible)));
                if (pos == Page::first && step == ScrollStep::LostOverlap) {
                    insist(menus, "only simultaneous menu movement may require the next view");
                    verify(Page::before);
                    continue;
                }
                insist(step == (pos ? ScrollStep::Extended : ScrollStep::Started), "advance at every verified stop");
                if (pos > Page::first)
                    insist(stitch.viewport_length() == (visible ? Page::edge : Page::h), "restore viewport length after dismissal");
                verify(pos);
                stops.push_back(pos);
            }
            while (stops.size() > 1) {
                stops.pop_back();
                insist(stitch.undo(), "undo the footer transition once");
                verify(stops.back());
            }
            insist(!stitch.undo(), "a deferred frame creates no phantom undo step");
        }
    }
    const Page page{true, false};
    for (int fault : {0, 1, 2, 3}) {
        ScrollStitcher stitch;
        for (int pos : {0, 96, Page::before, Page::first}) stitch.ingest(page.frame(pos, pos == Page::first));
        auto next = page.frame(408, true);
        // The old shadow has scrolled onto an unshaded part of the new
        // view. The last frame's own shadow has no such counterpart.
        const int exposed = Page::edge + 2 - (408 - Page::first);
        const int y = std::array{210, exposed, Page::h - 12, Page::edge + 2}[fault];
        next.row(y)[Page::w / 2] ^= 0x00123456;
        const auto changed = next.row(y)[Page::w / 2];
        stitch.ingest(std::move(next));
        if (fault == 3)
            insist(stitch.viewport_length() == Page::edge && stitch.finish().row(408 + y)[Page::w / 2] == changed,
                   "preserve the newest shadow pixels without guessing what they cover");
        else
            insist(stitch.viewport_length() == Page::h, "reject a conflict in overlapping text, shadow evidence or footer");
    }
    for (bool menus : {false, true}) for (int final : {408, 512}) {
        const Page test{true, menus};
        ScrollStitcher stitch;
        const int earlier = final == 512 ? 451 : menus ? Page::before : Page::first;
        for (int pos : {0, 96, Page::before, Page::first, 408, 451, 512}) {
            if (pos > final) break;
            stitch.ingest(test.frame(pos, pos >= Page::first));
        }
        auto revised = test.frame(final, true);
        revised.row(Page::h - 10)[95] ^= 0x00ff00;
        auto expected = test.expected(final, true);
        expected.row(final + Page::h - 10)[95] ^= 0x00ff00;
        insist(stitch.ingest(revised) == ScrollStep::Revisited && equal(stitch.finish(), expected),
               "use the visible banner after a stationary control changes");
        auto clear = test.frame(final, false);
        insist(stitch.ingest(clear) == ScrollStep::Revisited && stitch.viewport_length() == Page::h &&
               stitch.ingest(clear) == ScrollStep::Unchanged && equal(stitch.finish(), test.expected(final, false)),
               "dismiss the footer without requiring another wheel step");
        insist(stitch.undo() && stitch.position() == earlier &&
               equal(stitch.finish(), test.expected(earlier, earlier >= Page::first)),
               "undo after repeated stationary changes restores the real previous footer");
    }

    ScrollStitcher limited(ScrollAxis::Vertical, Page::h + 400);
    for (int pos : {0, 96, Page::before, Page::first}) limited.ingest(page.frame(pos, pos == Page::first));
    const auto before = limited.finish();
    insist(limited.ingest(page.frame(408, true)) == ScrollStep::Limit && equal(before, limited.finish()) &&
           limited.viewport_length() == Page::h, "reject oversized footer adoption without mutating the old extent");
}
} // namespace

void verify_scroll_navigation() {
    for (bool banner : {false, true}) for (bool clipped : {false, true}) verify_stopping_menu(banner, clipped);
    verify_margin_in_gap();
    verify_menu_highlights();
    verify_dense_menu_fill();
    verify_menu_footer();
    verify_footer_evidence();
    verify_fling_past_outer_bar();
    verify_late_footer();
    verify_full_window_edges();
    verify_long_rebound();
    verify_outside_directory_stroke();
}
