#include "core/scroll_gutters.hpp"
#include "core/scroll_motion.hpp"

#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <utility>

namespace wsnip::scroll_detail {
struct GutterSeed {
    struct Row { uint64_t texture; std::array<uint32_t, 8> borders; };
    struct Side { int width{}; std::vector<Row> rows; };
    std::array<Side, 2> sides;
    int position{};
};

namespace {
bool same(const uint32_t* a, const uint32_t* b, int count) {
    return std::memcmp(a, b, static_cast<size_t>(count) * sizeof(*a)) == 0;
}

// Only landmarks unique in both captures vote. A repeating border or ruled
// list cannot give hundreds of votes to a convenient, but shorter, shift.
std::unordered_map<uint64_t, int> unique_rows(const ContextRows& image, Rect body) {
    const auto keys = context_landmarks(image, body);
    std::unordered_map<uint64_t, int> rows;
    for (int y = 0; y < image.height(); ++y) {
        if (!keys[y]) continue;
        const auto [it, fresh] = rows.emplace(keys[y], y);
        if (!fresh) it->second = -1;
    }
    return rows;
}

std::optional<int> article_displacement(const ContextRows& first, const ContextRows& next, Rect body) {
    const auto a = unique_rows(first, body), b = unique_rows(next, body);
    const int h = first.height();
    struct Votes { int count{}, inside{}, above{}, below{}; };
    std::vector<Votes> votes(2 * h - 1);
    const auto inside = [&](int y, int pad) { return y >= body.top - pad && y < body.bottom + pad; };
    for (const auto& [key, y] : a) {
        const auto it = b.find(key);
        if (y < 0 || it == b.end() || it->second < 0) continue;
        const int z = it->second, index = h - 1 + y - z;
        const bool small = std::abs(y - z) <= body.height() / 4;
        const int margin = small ? body.height() : body.height() / 2;
        if (!inside(y, margin) && !inside(z, margin)) continue;
        auto& v = votes[index];
        ++v.count;
        v.inside += inside(y, 0) || inside(z, 0);
        v.above += std::max(y, z) < body.top;
        v.below += std::min(y, z) >= body.bottom;
    }
    const auto by_count = [](Votes a, Votes b) { return a.count < b.count; };
    const auto best = std::max_element(votes.begin(), votes.end(), by_count);
    const auto index = static_cast<int>(best - votes.begin());
    const int dy = index - (h - 1);
    const auto winner = std::exchange(*best, Votes{});
    if (winner.count < 8 || std::max_element(votes.begin(), votes.end(), by_count)->count * 2 >= winner.count) return {};
    const int distance = std::abs(dy);
    // A nearly blank strip can move by a few pixels. Require distinct marks
    // above AND below, then verify that the selection itself moved as well.
    if (winner.inside < 4 && (distance > body.height() / 4 || std::min(winner.above, winner.below) < 4)) return {};
    const int witness = body.height() / 3;
    if (!distance || distance > body.bottom - witness || body.top + distance + witness > h) return {};
    return dy;
}

struct Edge { int left, right; };

// Keep the whole gap in this comparison. A playing card at the far end of
// either selection can legitimately change between the two screen captures.
std::optional<std::array<Edge, 2>> verify_article(const ContextRows& upper, const ContextRows& lower, Rect core,
                                                   int distance, int start, int end, PanelInsets known) {
    const int width = upper.width(), half = core.width() / 2;
    int left = known.left, right = width - known.right, before = 0, after = 0;
    std::array<int, 2> moved{};
    for (int y = start; y < end; ++y) {
        const auto a = upper.row(y), b = lower.row(y - distance);
        if (!same(a + core.left, b + core.left, core.width())) return {};
        const auto still = upper.row(y - distance);
        const bool left_moves = !same(b + core.left, still + core.left, half);
        const bool right_moves = !same(b + core.left + half, still + core.left + half, core.width() - half);
        moved[0] += left_moves; moved[1] += right_moves;
        if (left_moves || right_moves) { before += y < core.bottom; after += y >= core.top + distance; }
        for (int x = core.left - 1; x >= left; --x) if (a[x] != b[x]) { left = x + 1; break; }
        for (int x = core.right; x < right; ++x) if (a[x] != b[x]) { right = x; break; }
    }
    if ((!left && right == width) || std::min({moved[0], moved[1], before, after}) < 4) return {};
    return std::array<Edge, 2>{{{0, left}, {right, width}}};
}

constexpr int max_period = 32;
using Tile = std::array<uint32_t, max_period>;

bool has_edge_texture(const ContextRows& image, Rect selected) {
    const int limit = std::min(max_period, (selected.width() / 8 - 4) / 3);
    for (int y = selected.top; y < selected.bottom; y += std::max(1, selected.height() / 4)) {
        const auto row = image.row(y);
        for (int p = 2; p <= limit; ++p) {
            for (const int x : {4, image.width() - 4 - 3 * p}) {
                if (same(row + x, row + x + p, p * 2) && !same(row + x, row + x + 1, p - 1)) return true;
            }
        }
    }
    return false;
}

int period_of(const uint32_t* pixels, int width) {
    if (width < 6 || same(pixels, pixels + 1, width - 1)) return 0;
    for (int period = 2; period <= std::min(max_period, width / 3); ++period)
        if (same(pixels, pixels + period, width - period)) return period;
    return 0;
}

int phase(int offset, int period) { return (offset % period + period) % period; }

uint64_t texture_hash(const uint32_t* pixels, int count) {
    uint64_t hash = 14695981039346656037ull;
    for (int x = 0; x < count; ++x) hash = (hash ^ pixels[x]) * 1099511628211ull;
    return hash;
}

// A thin printed rule may occur at only a few screen phases. Its interior
// repeats exactly. At each border pixel use only a colour witnessed over the
// same tile colour on that kind of rule. Conflicting observations reject it.
bool complete_scanline(const std::map<Tile, const uint32_t*>& samples, const Tile& target,
                       int period, int width, int cap, uint32_t* output, const uint32_t* original) {
    using Palette = std::map<uint32_t, uint32_t>;
    std::array<Palette, 8> borders;
    std::array<bool, 8> plain{};
    plain.fill(true);
    const auto column = [width, cap](int i) { return i < cap ? i : width - 2 * cap + i; };
    for (const auto& [tile, row] : samples) {
        const auto first = row + cap, end = first + 2 * period - 1;
        const bool same_style = std::search(first, end, target.begin(), target.begin() + period) != end;
        for (int i = 0; i < 2 * cap; ++i) {
            const int x = column(i);
            const auto base = tile[phase(x - cap, period)];
            plain[i] &= base == row[x];
            if (!same_style) continue;
            const auto [it, fresh] = borders[i].emplace(base, row[x]);
            if (!fresh && it->second != row[x]) return false;
        }
    }
    for (int i = 0; i < 2 * cap; ++i) {
        const int x = column(i);
        const auto base = target[phase(x - cap, period)];
        if (plain[i]) { output[x] = base; continue; }
        if (const auto it = borders[i].find(base); it != borders[i].end()) { output[x] = it->second; continue; }
        // A vertical border can be several physical pixels wide. Borrow a
        // neighbour's sample only if both columns draw the same border over
        // every colour already observed here, including at least two shades.
        std::optional<uint32_t> color;
        for (int j = i < cap ? 0 : cap; j < (i < cap ? cap : 2 * cap); ++j) {
            const auto it = borders[j].find(base);
            if (it == borders[j].end() || borders[i].size() < 2 ||
                !std::includes(borders[j].begin(), borders[j].end(), borders[i].begin(), borders[i].end())) continue;
            if (color && *color != it->second) return false;
            color = it->second;
        }
        // A thin rule may expose just one underlying shade in this
        // column. On a verified full rail the other rim can supply the
        // missing shade, but must reproduce the source pixel as well.
        if (!color && original) {
            const auto before = original[cap + phase(x - cap, period)];
            for (int j = 0; j < 2 * cap; ++j) {
                const auto a = borders[j].find(before), b = borders[j].find(base);
                if (a == borders[j].end() || a->second != original[x] || b == borders[j].end()) continue;
                if (!std::includes(borders[j].begin(), borders[j].end(), borders[i].begin(), borders[i].end())) continue;
                if (color && *color != b->second) return false;
                color = b->second;
            }
        }
        // The output already contains the real source pixel. Keep that border
        // pixel if this shade never appeared in the reference phase.
        if (color) output[x] = *color;
    }
    for (int x = cap; x < width - cap; ++x) output[x] = target[(x - cap) % period];
    return true;
}

struct GutterPositions {
    int upper, lower;
    bool allow_border_variants{};
};

// A CSS background can stay fixed on screen while horizontal rules scroll
// across it. Compare the actual repeating tile at both phases, including the
// colour of a rule. The narrow outside border comes from an observed scanline.
bool copy_gutter(const ContextRows& upper, const ContextRows& lower, GutterPositions positions, int distance, Edge edge,
                 int start, int end, int output_top, Image& output, const GutterSeed* seed, size_t side,
                 int incoming_position, bool& original_phase) {
    const int width = edge.right - edge.left;
    if (!width) return true;
    const auto [upper_position, lower_position, allow_border_variants] = positions;
    const int texture_step = lower_position - upper_position;
    const int cap = std::min(4, width / 8), inner = width - 2 * cap;
    int period = 0;
    for (int y = start; y < end && !period; ++y) period = period_of(upper.row(y) + edge.left + cap, inner);
    if (!period) return false;
    original_phase &= !phase(incoming_position, period);
    // Either diagonal orientation is possible. Every row must agree on the
    // orientation, even when the selection contains long stretches of fill.
    bool forward = true, backward = true;
    using Samples = std::map<Tile, const uint32_t*>;
    Samples sources;
    bool variants = false;
    const auto key = [&](const uint32_t* row) {
        Tile tile{};
        std::copy_n(row + cap, period, tile.begin());
        return tile;
    };
    const auto remember = [&](const uint32_t* row) {
        const auto [it, fresh] = sources.emplace(key(row), row);
        if (!fresh && !same(row, it->second, width)) variants = true;
        return (!variants || allow_border_variants) && sources.size() <= 256;
    };
    const auto observed = [&](const uint32_t* row) {
        const auto it = sources.find(key(row));
        return it != sources.end() && same(it->second, row, width);
    };
    const auto verify_row = [&](int y, bool learn) {
        const auto a = upper.row(y) + edge.left, b = lower.row(y - distance) + edge.left;
        if (!same(a + cap, a + cap + period, inner - period) || !same(b + cap, b + cap + period, inner - period)) return false;
        forward &= same(a + cap, b + cap + phase(texture_step, period), period);
        backward &= same(a + cap, b + cap + phase(-texture_step, period), period);
        return (forward || backward) && (!learn || (remember(a) && remember(b)));
    };
    for (int y = start; y < end; ++y) if (!verify_row(y, true)) return false;
    const auto incoming_row = [&](int line) {
        return (output_top ? lower.row(output_top + line - distance) : upper.row(line)) + edge.left;
    };
    if (allow_border_variants) {
        // A whole-window extension is visible in the incoming frame.
        // Include each periodic row before looking up a different phase.
        for (int line = 0; line < output.height(); ++line) {
            const auto* row = incoming_row(line);
            if (!same(row + cap, row + cap + period, inner - period) || !remember(row)) return false;
        }
    }
    // A rule can continue over the inner border without changing the tile.
    // Only split its palette if the adjacent article pixel distinguishes
    // every conflicting observation in both views.
    std::map<uint32_t, Samples> borders;
    const auto neighbor = [&](const uint32_t* row) { return edge.left ? row[-1] : row[width]; };
    if (variants) {
        size_t total = 0;
        const auto remember_border = [&](const uint32_t* row) {
            const auto [it, fresh] = borders[neighbor(row)].emplace(key(row), row);
            return fresh ? ++total <= 256 : same(row, it->second, width);
        };
        for (int y = start; y < end; ++y)
            if (!remember_border(upper.row(y) + edge.left) || !remember_border(lower.row(y - distance) + edge.left)) return false;
        for (int line = 0; line < output.height(); ++line)
            if (!remember_border(incoming_row(line))) return false;
    }
    const bool from_upper = !phase(upper_position, period), from_lower = !phase(lower_position, period);
    if (forward && backward && phase(upper_position, period) != phase(-upper_position, period)) {
        // A movement by whole tiles hides the slope. Adjacent scanlines of
        // the same stripe still show which way the raster runs.
        int positive = 0, negative = 0;
        const auto compare = [&](int stride) {
            for (int y = start + stride; y < end; ++y) {
                const auto now = upper.row(y) + edge.left + cap, prior = upper.row(y - stride) + edge.left + cap;
                const bool plus = same(now, prior + stride, period), minus = same(now + stride, prior, period);
                positive += plus && !minus;
                negative += minus && !plus;
            }
        };
        compare(1);
        // Alternating coverage can make adjacent scanlines incomparable.
        // Check the exact phase required for the output instead.
        if (!positive && !negative) {
            const int shift = phase(upper_position, period);
            const int stride = std::min(shift, period - shift);
            if (stride > 1) compare(stride);
        }
        if (std::max(positive, negative) < 2 || (positive && negative)) return false;
        forward = positive > 0;
    }
    bool supplemented = false;
    for (int line = 0; line < output.height(); ++line) {
        const int y = output_top + line;
        const auto a = y < upper.height() ? upper.row(y) + edge.left : nullptr;
        const auto b = y >= distance ? lower.row(y - distance) + edge.left : nullptr;
        if (a && b && (y < start || y >= end) && !verify_row(y, false)) return false;
        auto donor = from_upper ? a : nullptr;
        if (!donor && from_lower) donor = b;
        if (!donor) {
            const auto row = a ? a : b;
            if (!same(row + cap, row + cap + period, inner - period)) return false;
            const int position = a ? upper_position : lower_position;
            const int shift = phase(forward ? position : -position, period);
            const auto target = key(row + shift);
            if (!variants && !sources.contains(target) && !supplemented) {
                // Elsewhere in the two captures the same printed rule may
                // expose another phase. Require its partner to be an exact
                // scanline already seen at the join before borrowing a row.
                for (int probe = distance; probe < upper.height() && sources.size() < 256; ++probe) {
                    if (probe >= start && probe < end) continue;
                    const auto u = upper.row(probe) + edge.left, l = lower.row(probe - distance) + edge.left;
                    if (!same(u + cap, u + cap + period, inner - period) || !same(l + cap, l + cap + period, inner - period) ||
                        !same(u + cap, l + cap + phase(forward ? texture_step : -texture_step, period), period)) continue;
                    if (observed(u)) sources.emplace(key(l), l);
                    else if (observed(l)) sources.emplace(key(u), u);
                }
                supplemented = true;
            }
            const auto& palette = variants ? borders[neighbor(row)] : sources;
            if (palette.empty()) return false;
            const auto it = palette.find(target);
            if (it == palette.end()) {
                auto dest = output.row(line) + edge.left;
                if (!complete_scanline(palette, target, period, width, cap, dest, allow_border_variants ? row : nullptr))
                    return false;
                continue;
            }
            donor = it->second;
        }
        std::copy_n(donor, width, output.row(line) + edge.left);
    }
    if (seed && width == seed->sides[side].width) {
        const auto& rows = seed->sides[side].rows;
        const int first = output_top + upper_position - seed->position;
        const int last = std::min(output.height(), static_cast<int>(rows.size()) - first);
        for (int i = std::max(0, -first); i < last; ++i) {
            auto dest = output.row(i) + edge.left;
            const auto& original = rows[first + i];
            if (texture_hash(dest + cap, inner) != original.texture) continue;
            std::copy_n(original.borders.begin(), cap, dest);
            std::copy_n(original.borders.begin() + cap, cap, dest + width - cap);
        }
    }
    return true;
}
// An outer rail must repeat for its entire height. The last few pixels
// can carry a vertical rule over the pattern. Stop before plain padding
// or text and check the precise tile shift in copy_gutter.
struct Rail { int width{}, period{}; };
Rail patterned_edge(const ContextRows& image, bool right) {
    const int limit = image.width() / 8, h = image.height();
    constexpr int cap = 4;
    int period = 0;
    for (int y = 0; y < h && !period; y += std::max(1, h / 5)) {
        for (int p = 2; p <= max_period && cap + p * 3 <= limit; ++p) {
            const auto* row = image.row(y) + (right ? image.width() - cap - p * 3 : cap);
            if (same(row, row + p, 2 * p) && !same(row, row + 1, p - 1)) {
                period = p;
                break;
            }
        }
    }
    if (!period) return {};
    const auto pixel = [&](int y, int x) { return image.row(y)[right ? image.width() - 1 - x : x]; };
    int inner = limit;
    for (int y = 0; y < h; ++y) {
        for (int x = cap + period; x < inner; ++x) {
            if (pixel(y, x) == pixel(y, x - period)) continue;
            inner = x;
            break;
        }
        if (inner < cap + period * 3) return {};
    }
    int width = inner;
    while (width < std::min(inner + cap, limit)) {
        int edges = 0, covered = 0;
        for (int y = 1; y < h; ++y) {
            edges += pixel(y, width) != pixel(y - 1, width);
            covered += pixel(y, width) != pixel(y, width - period);
        }
        if (edges * period < h || covered * 4 < h * 3) break;
        ++width;
    }
    return width >= 2 * cap + period * 3 && width < limit ? Rail{width, period} : Rail{};
}

// An opaque toolbar may include a one- or two-pixel translucent divider.
// Count only a shared line which does not follow the article as it moves.
int divider_end(const Image& upper, const Image& lower, int top, int distance) {
    const int w = upper.width();
    int y = top;
    for (; y < top + 4 && y + distance < upper.height(); ++y) {
        const auto* a = upper.row(y);
        const auto* b = lower.row(y);
        const auto* shifted = upper.row(y + distance);
        if (!same(a, a + 1, w - 1) && !same(b, b + 1, w - 1)) break;
        int stationary = 0, moves = 0;
        for (int x = 0; x < w; ++x) {
            stationary += a[x] == b[x];
            moves += shifted[x] == b[x];
        }
        if (stationary * 10 < w * 9 || moves * 4 > w) break;
    }
    return y;
}

int color_delta(uint32_t a, uint32_t b) {
    int delta = 0;
    for (int shift = 0; shift < 24; shift += 8)
        delta = std::max(delta, std::abs(int((a >> shift) & 255) - int((b >> shift) & 255)));
    return delta;
}

bool strokes_in_both(const uint32_t* a, const uint32_t* b, int left, int right, int threshold) {
    int old_edges = 0, new_edges = 0;
    for (int x = left + 1; x < right; ++x) {
        old_edges += color_delta(a[x - 1], a[x]) > threshold;
        new_edges += color_delta(b[x - 1], b[x]) > threshold;
        if (old_edges >= 4 && new_edges >= 4) return true;
    }
    return false;
}

// A title in an animated card may straddle the cut. The new frame must
// show the entire changed run. Require multiple glyph edges in each view
// so a caret or a rectangular overlay cannot trigger a replacement.
bool label_crossing_cut(const ContextRows& upper, const ContextRows& lower, Rect box, int dy) {
    const int distance = std::abs(dy);
    if (box.width() < 24 || box.width() > upper.width() / 6 || box.height() > upper.height() / 12 ||
        box.height() > distance / 2 || box.top < 0 || box.bottom > upper.height() - distance ||
        (dy > 0 ? box.bottom != upper.height() - distance : box.top != 0)) return false;
    int shared = 0;
    for (int y = box.top; y < box.bottom; ++y) {
        const auto* a = upper.row(y + distance);
        const auto* b = lower.row(y);
        shared += strokes_in_both(a, b, box.left, box.right, 48);
    }
    return shared >= 4;
}

// Fixed decoration can also be visible through gaps between panels.
// Require independent strokes across the article before this pixel check.
// A small repaint of one or two lines is only safe away from either cut.
bool article_over_texture(const ContextRows& upper, const ContextRows& lower, int dy, bool first,
                          Rail leading, Rail trailing, Rect& label, Rect picture = {}) {
    const int left = leading.width, right = upper.width() - trailing.width;
    const int period = leading.period == trailing.period ? leading.period : 0;
    const int distance = std::abs(dy);
    const int overlap = upper.height() - distance, width = right - left;
    const int area = width * overlap;
    int changed = 0, background = 0, stationary = 0;
    int ink = 0, lines = 0, blocks = 0, last = -1;
    Rect box{right, overlap, left, 0};
    for (int y = 0; y < overlap; ++y) {
        const auto* a = upper.row(y + distance);
        const auto* b = lower.row(y);
        if (same(a + left, b + left, width)) continue;
        const auto* earlier = upper.row(y);
        const auto* later = lower.row(y + distance);
        for (int x = left; x < right; ++x) {
            if (a[x] == b[x]) continue;
            if ((a[x] ^ b[x]) & 0xff000000u) return false;
            if (picture.contains({x, y})) continue;
            if (++changed > area / 8) return false;
            const int delta = color_delta(a[x], b[x]);
            if (delta <= 1) continue;
            if (delta <= 32) {
                ++background;
                const auto repeats = [&](int step) {
                    const int end = x + 2 * step;
                    return step && end >= left && end < right && a[x] == a[x + step] && a[x] == a[end] &&
                           b[x] == b[x + step] && b[x] == b[end];
                };
                stationary += earlier[x] == b[x] || later[x] == a[x] || repeats(period) || repeats(-period);
                continue;
            }
            if (first || !picture.empty() || ++ink > area / 128) return false;
            box.left = std::min(box.left, x);
            box.right = std::max(box.right, x + 1);
            box.top = std::min(box.top, y);
            box.bottom = y + 1;
            if (last == y) continue;
            if (last + 1 < y && ++blocks > 2) return false;
            if (++lines > overlap / 8) return false;
            last = y;
        }
    }
    if ((changed && changed < 32) || stationary * 5 < background * 4 || (ink && (ink < 24 || lines < 8))) return false;
    if (ink && (box.top < 8 || box.bottom > overlap - 8)) {
        if (!label_crossing_cut(upper, lower, box, dy)) return false;
        label = box.offset(0, std::max(0, -dy));
    }
    return true;
}

// A slideshow can change at the cut while text above it and an adjacent
// column scroll together. Only marks *outside* the slide may establish
// the movement. Both halves of its column must have their own witnesses.
bool text_beyond_picture(const ContextRows& upper, const ContextRows& lower, Rect region, int distance) {
    if (region.height() < 48) return false;
    const auto old = unique_rows(upper, region), now = unique_rows(lower, region);
    int aligned = 0, first = region.bottom, last = region.top;
    for (const auto& [key, y] : now) {
        if (y < region.top || y >= region.bottom) continue;
        const auto other = old.find(key);
        if (other == old.end()) continue;
        if (other->second == y) return false;
        if (other->second != y + distance) continue;
        ++aligned;
        first = std::min(first, y);
        last = std::max(last, y);
    }
    return aligned >= 12 && last - first >= region.height() / 32;
}

// Count from the seam into the overlap. Require one broad, textured image
// crossing the seam, optionally followed by one short caption inside its
// horizontal bounds. Reject a plain sheet or changes on both sides.
Rect picture_crossing_cut(const ContextRows& upper, const ContextRows& lower, int dy, int left, int right) {
    const int distance = std::abs(dy), overlap = upper.height() - distance;
    const int width = right - left, middle = left + width / 2;
    int first = right, last = left, rows = 0, textured = 0;
    int extent = 0, caption = 0, glyphs = 0;
    for (int i = 0; i < overlap; ++i) {
        const int y = dy > 0 ? overlap - 1 - i : i;
        const auto* a = upper.row(y + distance);
        const auto* b = lower.row(y);
        int begin = right, end = left, ink = 0;
        if (!same(a + left, b + left, width)) {
            for (int x = left; x < right; ++x) {
                if (a[x] == b[x] || color_delta(a[x], b[x]) <= 32) continue;
                begin = std::min(begin, x);
                end = x + 1;
                ++ink;
            }
        }
        if (!ink) {
            if (!i) return {};
            continue;
        }
        if (i == rows) {
            if (ink < width / 8 || end - begin < width / 5) return {};
            first = std::min(first, begin);
            last = std::max(last, end);
            if (first < left + 4 || last > right - 4 || (first < middle + 4 && last > middle - 4)) return {};
            ++rows;
            textured += strokes_in_both(a, b, begin, end, 12);
        } else {
            if ((caption ? i != extent : i - rows > overlap / 8) || begin < first - 2 || end > last + 2 ||
                ink * 2 > last - first || ++caption > overlap / 10) return {};
            glyphs += strokes_in_both(a, b, begin, end, 48);
        }
        extent = i + 1;
    }
    if (rows < std::max(24, overlap / 8) || textured * 2 < rows || (caption && glyphs < 4)) return {};
    const bool on_left = last < middle;
    // The other column must follow the article near both ends, even if
    // the picture column has only a few lines of text above the slide.
    const int other_left = on_left ? middle : left, other_right = on_left ? right : middle;
    for (int i = 0; i < 2; ++i) {
        const Rect region{other_left, i * overlap / 2, other_right, (i + 1) * overlap / 2};
        if (!text_beyond_picture(upper, lower, region, distance)) return {};
    }
    const int x = on_left ? left : middle, end = on_left ? middle : right;
    for (int i = 0; i < 2; ++i) {
        const Rect region{x + i * (end - x) / 2, dy > 0 ? 0 : extent,
                          x + (i + 1) * (end - x) / 2, dy > 0 ? overlap - extent : overlap};
        if (!text_beyond_picture(upper, lower, region, distance)) return {};
    }
    // Keep the two antialiased edge pixels next to the high-contrast image.
    return {first - 2, dy > 0 ? overlap - extent : 0, last + 2, dy > 0 ? overlap : extent};
}
} // namespace

std::optional<TiledWindow> tiled_window_travel(const Frame& previous, const Frame& incoming,
                                               std::optional<Margins> fixed, int position, int predicted,
                                               bool reconstructed, const Match* accepted) {
    const auto& a = previous.image;
    const auto& b = incoming.image;
    const int w = a.width(), h = a.height();
    if (a.bounds() != b.bounds() || w < 240 || h < 180 || h > ContextKeyCache::max_rows ||
        !has_edge_texture(a, a.bounds()) || !has_edge_texture(b, b.bounds())) return {};
    int dy = accepted ? accepted->displacement : 0;
    bool distributed = false;
    if (!accepted) {
        const auto motion = measure_motion(a, b, a.bounds());
        if (!motion.dy || !motion.spans_overlap || (!motion.spans_article && *motion.dy != predicted)) return {};
        dy = *motion.dy;
        distributed = motion.spans_article;
    }
    const int distance = std::abs(dy);
    // The verified article match can exclude blank bands that happen to
    // line up at both ends of the first pair. A raw stationary-row count
    // would otherwise mistake them for the toolbar and a fixed footer.
    auto bars = fixed ? *fixed : (accepted ? accepted->fixed : stationary_margins(previous, incoming));
    if (bars.top > h / 5 || bars.bottom || distance < 4 || distance * 3 > (h - bars.top) * 2) return {};
    const bool down = dy > 0;
    if (!fixed && bars.top) {
        if (!same(a.row(0), b.row(0), w * bars.top)) return {};
        bars.top = divider_end(down ? a : b, down ? b : a, bars.top, distance);
    }
    const Rect body{0, bars.top, w, h};
    const ContextRows upper(down ? a : b, body), lower(down ? b : a, body);
    const auto leading = patterned_edge(upper, false);
    const int left = leading.width;
    if (!left) return {};
    const auto trailing = patterned_edge(upper, true);
    const int right = trailing.width;
    if (!right) return {};
    bool verify_body = !accepted;
    if (accepted) {
        // A normal match already verified the article. Only replace panel
        // guesses inside a confirmed rail. Preserve real menus and headings.
        const auto& panels = accepted->panels;
        if (accepted->incoming_top > bars.top || accepted->fixed.bottom) return {};
        if ((panels[0] && panels[0]->first > left) || (panels[1] && panels[1]->last < w - right)) {
            const auto check = measure_motion(a, b, a.bounds());
            if (check.dy != dy || !check.spans_overlap) return {};
            distributed = check.spans_article;
            verify_body = true;
        }
    }
    // An ordinary article match can still cut a label in two. Check the
    // shared strip before deciding whether its old pixels can be replaced.
    Rect label{};
    if (!article_over_texture(upper, lower, dy, !fixed, leading, trailing, label) && verify_body) {
        if (!distributed || !fixed || reconstructed || !predicted || (predicted > 0) != down) return {};
        const auto picture = picture_crossing_cut(upper, lower, dy, left, w - right);
        if (picture.empty() || !article_over_texture(upper, lower, dy, false, leading, trailing, label, picture)) return {};
        label = picture.offset(0, std::max(0, -dy));
    }
    const int top = down ? body.height() : 0;
    const int start = down ? h - distance : bars.top;
    Image extension = b.crop({0, start, w, start + distance});
    // Undo reconstructs from aligned strips. Its tile is in the original
    // phase even when the article itself is far from the starting position.
    const int anchor = reconstructed ? 0 : position;
    const GutterPositions positions{down ? anchor : position + dy, down ? position + dy : anchor, true};
    bool original = true;
    const std::array<Edge, 2> edges{{{0, left}, {w - right, w}}};
    for (size_t i = 0; i < edges.size(); ++i)
        if (!copy_gutter(upper, lower, positions, distance, edges[i], distance, body.height(), top,
                         extension, nullptr, i, position + dy, original)) return {};
    ContextTravel travel{dy, {}, {}, std::move(extension), {left, right}, original};
    if (!down) travel.extension_top = bars.top;
    if (!label.empty()) travel.illustration = label.offset(0, bars.top);
    return TiledWindow{bars, std::move(travel)};
}

// Keep only a texture fingerprint and the narrow border pixels from each
// starting row. Successive captures and undo share it for this scroll session.
std::shared_ptr<const GutterSeed> remember_gutter_seed(const ContextView& previous, PanelInsets gutters) {
    auto seed = std::make_shared<GutterSeed>();
    seed->position = previous.position;
    for (int side = 0; side < 2; ++side) {
        const int width = side ? gutters.right : gutters.left;
        if (!width) continue;
        auto& ref = seed->sides[side];
        ref.width = width;
        const int cap = std::min(4, width / 8), start = side ? previous.image.width() - width : 0;
        ref.rows.resize(previous.image.height());
        for (int y = 0; y < previous.image.height(); ++y) {
            const auto pixels = previous.image.row(y) + start;
            auto& row = ref.rows[y];
            row.texture = texture_hash(pixels + cap, width - 2 * cap);
            std::copy_n(pixels, cap, row.borders.begin());
            std::copy_n(pixels + width - cap, cap, row.borders.begin() + cap);
        }
    }
    return seed;
}

void refresh_gutter_seed(ContextSample& current, Rect alignment) {
    if (!current.seed || std::abs(current.position - current.seed->position) >= current.selection.height())
        current.seed = remember_gutter_seed(current.view(alignment), current.gutters);
}

std::optional<ContextTravel> tiled_gutter_travel(const ContextView& previous, const ContextRows& incoming, bool& unresolved) {
    const auto selected = previous.selection;
    const int inset = selected.width() / 8;
    if (inset < 8 || ((!previous.gutters.left && !previous.gutters.right) && !has_edge_texture(previous.image, selected))) return {};
    const Rect core{inset, selected.top, selected.right - inset, selected.bottom};
    const auto dy = article_displacement(previous.image, incoming, core);
    if (!dy) return {};
    const bool down = *dy > 0;
    const int distance = std::abs(*dy), trim = selected.height() / 8;
    const int start = std::max(distance, selected.top + trim);
    const int end = std::min(incoming.height(), selected.bottom + distance - trim);
    const auto& upper = down ? previous.image : incoming;
    const auto& lower = down ? incoming : previous.image;
    const auto edges = verify_article(upper, lower, core, distance, start, end, previous.gutters);
    if (!edges) return {};
    const int top = down ? selected.bottom : selected.top;
    const int upper_position = previous.position + (down ? 0 : *dy);
    // Prefer the pixels the user saw inside the incoming selection. Only the
    // gap uses additional captured rows, visible in both views of the article.
    Image extension(selected.width(), distance);
    for (int y = top; y < top + distance; ++y) {
        const auto source = down && y >= selected.top + distance ? lower.row(y - distance) : upper.row(y);
        std::copy_n(source, selected.width(), extension.row(y - top));
    }
    bool original_phase = true;
    for (size_t side = 0; side < edges->size(); ++side) {
        if (copy_gutter(upper, lower, {upper_position, upper_position + distance}, distance, (*edges)[side], start, end, top, extension,
                        previous.seed, side, previous.position + *dy, original_phase)) continue;
        // A verified fling contradicts short, repeated lines in the selection.
        // Keep the original until a clear frame supplies the missing pixels.
        unresolved = distance >= selected.height() - std::max(20, selected.height() * 12 / 100);
        return {};
    }
    const PanelInsets gutters{edges->front().right, selected.width() - edges->back().left};
    return ContextTravel{*dy, {}, {}, std::move(extension), gutters, original_phase};
}
} // namespace wsnip::scroll_detail
