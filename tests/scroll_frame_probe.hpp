#pragma once
#include "core/scroll_stitcher.hpp"
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

namespace wsnip::fixture_probe {
// Only the generated test page is retained. Report counts and geometry.
inline Image source;
inline int initial{};
inline bool across{}, split{};
inline std::string steps;
inline int issues{};
struct Session {
    Session(Image pixels, bool horizontal, int offset, bool gap) {
        source = std::move(pixels);
        across = horizontal;
        initial = offset;
        split = gap;
        steps.clear();
        issues = 0;
    }
    ~Session() {
        if (issues || std::uncaught_exceptions()) std::fprintf(stderr, "Sample path %s\n", steps.c_str());
        source = {};
    }
};

inline void check(const Image& pixels, int offset, bool output, bool gap, int pos, bool gdi, const ScrollStitcher& stitch) {
    if (pixels.width() != source.width() || issues > 6) return;
    int different = 0, paper = 0, ink = 0, other = 0;
    int x0 = pixels.width(), y0 = pixels.height(), x1 = 0, y1 = 0;
    for (int y = 0; y < pixels.height(); ++y) {
        if (gap && (y == 420 || y == 421)) continue;
        const int row = offset + y + (gap && y > 421 ? 78 : 0);
        if (row < 0 || row >= source.height()) continue;
        const auto* expected = source.row(row);
        const auto* observed = pixels.row(y);
        if (!std::memcmp(observed, expected, pixels.width()*sizeof(uint32_t))) continue;
        for (int x = 0; x < pixels.width(); ++x) {
            if (observed[x] == expected[x]) continue;
            ++different;
            if (observed[x] == 0xfff7f4e8) ++paper;
            else if (observed[x] >= 0xff373a40 && observed[x] <= 0xff373a5f) ++ink;
            else ++other;
            x0 = std::min(x,x0); x1 = std::max(x+1,x1);
            y0 = std::min(y,y0); y1 = std::max(y+1,y1);
        }
    }
    if (!different) return;
    ++issues;
    std::fprintf(stderr, "Mismatch %s pos=%d start=%d size=%dx%d xy=%d:%d/%d:%d diff=%d fill=%d ink=%d foreign=%d gdi=%d ",
          output ? "canvas" : "input", pos,offset,pixels.width(),pixels.height(),x0,x1,y0,y1,different,paper,ink,other,int(gdi));
    stitch.report_fixture();
}
inline void sample(const ScrollStitcher& stitch, Image pixels, ScrollStep event, bool gdi) {
    if (source.empty() || event == ScrollStep::Unchanged) return;
    const int pos = stitch.position();
    if (steps.size() < 1900) steps += " " + std::to_string(int(event)) + "/" + std::to_string(pos);
    if (event == ScrollStep::LostOverlap) return;
    if (across) pixels = transpose(pixels);
    if (event == ScrollStep::Extended || event == ScrollStep::Started || event == ScrollStep::Revisited)
        check(pixels, initial + pos, false, false, pos, gdi, stitch);
    auto output = stitch.finish();
    if (across) output = transpose(output);
    const bool gap = split && output.height() > 420 && output.height() != 1040;
    if (!split || output.height() <= 420 || output.height() == 962 || output.height()==1040)
        check(output, initial + stitch.fixture_start(), true, gap, pos, gdi, stitch);
}
} // namespace wsnip::fixture_probe
