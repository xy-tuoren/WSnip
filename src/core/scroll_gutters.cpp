#include "core/scroll_gutters.hpp"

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
                       int period, int width, int cap, uint32_t* output) {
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
        // The output already contains the real source pixel. Keep that border
        // pixel if this shade never appeared in the reference phase.
        if (color) output[x] = *color;
    }
    for (int x = cap; x < width - cap; ++x) output[x] = target[(x - cap) % period];
    return true;
}

// A CSS background can stay fixed on screen while horizontal rules scroll
// across it. Compare the actual repeating tile at both phases, including the
// colour of a rule. The narrow outside border comes from an observed scanline.
bool copy_gutter(const ContextRows& upper, const ContextRows& lower, int upper_position, int distance, Edge edge,
                 int start, int end, int output_top, Image& output, const GutterSeed* seed, size_t side,
                 int incoming_position, bool& original_phase) {
    const int width = edge.right - edge.left;
    if (!width) return true;
    const int cap = std::min(4, width / 8), inner = width - 2 * cap;
    int period = 0;
    for (int y = start; y < end && !period; ++y) period = period_of(upper.row(y) + edge.left + cap, inner);
    if (!period) return false;
    original_phase &= !phase(incoming_position, period);
    // Either diagonal orientation is possible. Every row must agree on the
    // orientation, even when the selection contains long stretches of fill.
    bool forward = true, backward = true;
    std::map<Tile, const uint32_t*> sources;
    const auto key = [&](const uint32_t* row) {
        Tile tile{};
        std::copy_n(row + cap, period, tile.begin());
        return tile;
    };
    const auto remember = [&](const uint32_t* row) {
        const auto [it, fresh] = sources.emplace(key(row), row);
        return (fresh || same(row, it->second, width)) && sources.size() <= 256;
    };
    const auto observed = [&](const uint32_t* row) {
        const auto it = sources.find(key(row));
        return it != sources.end() && same(it->second, row, width);
    };
    const auto verify_row = [&](int y, bool learn) {
        const auto a = upper.row(y) + edge.left, b = lower.row(y - distance) + edge.left;
        if (!same(a + cap, a + cap + period, inner - period) || !same(b + cap, b + cap + period, inner - period)) return false;
        forward &= same(a + cap, b + cap + phase(distance, period), period);
        backward &= same(a + cap, b + cap + phase(-distance, period), period);
        return (forward || backward) && (!learn || (remember(a) && remember(b)));
    };
    for (int y = start; y < end; ++y) if (!verify_row(y, true)) return false;
    const int lower_position = upper_position + distance;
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
            if (!sources.contains(target) && !supplemented) {
                // Elsewhere in the two captures the same printed rule may
                // expose another phase. Require its partner to be an exact
                // scanline already seen at the join before borrowing a row.
                for (int probe = distance; probe < upper.height() && sources.size() < 256; ++probe) {
                    if (probe >= start && probe < end) continue;
                    const auto u = upper.row(probe) + edge.left, l = lower.row(probe - distance) + edge.left;
                    if (!same(u + cap, u + cap + period, inner - period) || !same(l + cap, l + cap + period, inner - period) ||
                        !same(u + cap, l + cap + phase(forward ? distance : -distance, period), period)) continue;
                    if (observed(u)) sources.emplace(key(l), l);
                    else if (observed(l)) sources.emplace(key(u), u);
                }
                supplemented = true;
            }
            const auto it = sources.find(target);
            if (it == sources.end()) {
                auto dest = output.row(line) + edge.left;
                if (!complete_scanline(sources, target, period, width, cap, dest)) return false;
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
} // namespace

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
        if (copy_gutter(upper, lower, upper_position, distance, (*edges)[side], start, end, top, extension,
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
