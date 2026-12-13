#include "core/scroll_motion.hpp"
#include "core/scroll_panels.hpp"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace wsnip::scroll_detail {
namespace {
constexpr unsigned full_mask = (1u << bands) - 1;

int luma(uint32_t pixel) {
    return static_cast<int>(((pixel >> 16) & 255) + 2 * ((pixel >> 8) & 255) + (pixel & 255));
}

int rgb_distance(uint32_t a, uint32_t b) {
    int distance = 0;
    for (int shift = 0; shift < 24; shift += 8)
        distance += std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
    return distance;
}

uint64_t signature(const Fingerprint& row, unsigned active) {
    uint64_t hash = 14695981039346656037ull;
    for (int i = 0; i < bands; ++i)
        if (active & (1u << i)) hash = (hash ^ row[i].hash) * 1099511628211ull;
    return hash;
}

bool detail(const Fingerprint& row, unsigned active) {
    for (int i = 0; i < bands; ++i)
        if ((active & (1u << i)) && row[i].range >= 20) return true;
    return false;
}

bool horizontal_edge(const Fingerprint& a, const Fingerprint& b, unsigned active) {
    int changed = 0, observed = 0;
    for (int i = 0; i < bands; ++i) {
        if (!(active & (1u << i))) continue;
        ++observed;
        if (std::abs(static_cast<int>(a[i].mean) - b[i].mean) > 24) ++changed;
    }
    return observed && changed * 3 >= observed * 2;
}

bool row_matches(const Fingerprint& a, const Fingerprint& b, unsigned active) {
    for (int i = 0; i < bands; ++i)
        if ((active & (1u << i)) && a[i].hash != b[i].hash) return false;
    return true;
}

unsigned active_bands(const Frame& a, const Frame& b) {
    unsigned result = 0;
    const int height = a.image.height();
    for (int y = 0; y < height && result != full_mask; ++y) {
        for (int i = 0; i < bands; ++i)
            if (a.rows[y][i].hash != b.rows[y][i].hash) result |= 1u << i;
    }
    return result;
}

int fixed_edge(const Frame& a, const Frame& b, unsigned active, bool reverse) {
    const int height = a.image.height();
    const int limit = height * 30 / 100;
    int textured = 0;
    int fixed_boundary = 0;
    int last_content = 0;
    int matched = 0;
    for (int index = 0; index < limit; ++index) {
        const int y = reverse ? height - 1 - index : index;
        if (!row_matches(a.rows[y], b.rows[y], active)) break;
        matched = index + 1;
        const int next = reverse ? y - 1 : y + 1;
        if (detail(a.rows[y], active)) { ++textured; last_content = matched; }
        if (horizontal_edge(a.rows[y], a.rows[next], active) && horizontal_edge(b.rows[y], b.rows[next], active))
            fixed_boundary = matched;
    }
    if (matched < 9 || matched == limit || textured < 3 || last_content < 3) return 0;
    // The empty part of a document can also stand still. Keep the common color break after
    // chrome, and avoid treating a plain run below the last header detail as fixed content.
    if (fixed_boundary >= last_content - 1 && fixed_boundary >= 9) return fixed_boundary;
    if (matched - last_content > 8) return 0;
    if (textured * 4 < matched) return 0;
    return matched;
}

struct RowEntry {
    uint64_t key{};
    bool textured{};
};

std::vector<RowEntry> entries(const Frame& frame, unsigned active) {
    const int height = frame.image.height();
    std::vector<RowEntry> result;
    result.reserve(height);
    for (int y = 0; y < height; ++y) {
        const auto& row = frame.rows[y];
        const bool edge = y > 0 && horizontal_edge(row, frame.rows[y - 1], active);
        result.push_back({signature(row, active), detail(row, active) || edge});
    }
    return result;
}

struct Candidate {
    int dy{};
    double score{std::numeric_limits<double>::infinity()};
};

bool header_divider(const Frame& frame, unsigned active, int boundary) {
    if (boundary < 9 || boundary > frame.image.height() * 30 / 100) return false;
    const auto& divider = frame.rows[boundary - 1];
    return !detail(divider, active) && horizontal_edge(divider, frame.rows[boundary], active);
}

// Short movements can align repeated rows in the translucent background before
// we reach the divider. Look for a shared edge that actually breaks alignment.
int stationary_divider(const Frame& a, const Frame& b, const std::vector<RowEntry>& earlier,
                       const std::vector<RowEntry>& incoming, unsigned active, int top, int bottom, int dy) {
    if (!dy) return top;
    const auto& upper = dy > 0 ? earlier : incoming;
    const auto& lower = dy > 0 ? incoming : earlier;
    const int step = std::abs(dy);
    const int end = std::min(bottom - step, a.image.height() * 30 / 100);
    int mismatches = 0;
    for (int y = top; y < end; ++y) {
        if (lower[y].key == upper[y + step].key) continue;
        if (++mismatches < 6 || !row_matches(a.rows[y], b.rows[y], active)) continue;
        if (header_divider(a, active, y + 1) && header_divider(b, active, y + 1)) return y + 1;
    }
    return top;
}

// Search for a disagreement confined to the leading edge under this displacement.
// Untextured rows can delimit the mismatch but cannot confirm the alignment.
int leading_occlusion(const std::vector<RowEntry>& a, const std::vector<RowEntry>& b,
                      int top, int bottom, int dy) {
    const auto& upper = dy > 0 ? a : b;
    const auto& lower = dy > 0 ? b : a;
    const int step = std::abs(dy);
    const int limit = static_cast<int>(a.size()) * 30 / 100;
    const int end = std::min(bottom - step, limit + min_displacement_overlap);
    int boundary = top, mismatches = 0, matching_detail = 0;
    for (int y = top; y < end; ++y) {
        if (lower[y].key != upper[y + step].key) {
            if (y >= limit) return top;
            boundary = y + 1;
            ++mismatches;
            matching_detail = 0;
        } else if (lower[y].textured && upper[y + step].textured) {
            if (++matching_detail >= 4) break;
        }
    }
    return matching_detail >= 4 && mismatches >= 6 && mismatches * 2 >= boundary - top ? boundary : top;
}

// Require some chrome that stays in screen coordinates, even though its background
// changes. A shared divider or repeated foreground edges both provide this evidence.
bool stationary_header(const Frame& a, const Frame& b, unsigned active, int boundary) {
    if (row_matches(a.rows[boundary - 1], b.rows[boundary - 1], active) &&
        horizontal_edge(a.rows[boundary - 1], a.rows[boundary], active) &&
        horizontal_edge(b.rows[boundary - 1], b.rows[boundary], active)) return true;
    const int width = scrollbar_start(a.image.width());
    const int probe_step = std::max(1, width / 256);
    int stationary_rows = 0;
    for (int y = 1; y < boundary; y += 2) {
        const auto* old = a.image.row(y);
        const auto* now = b.image.row(y);
        int edges = 0;
        for (int lane = 0; lane < bands; ++lane) {
            if (!(active & (1u << lane)) || a.rows[y][lane].hash == b.rows[y][lane].hash) continue;
            const int left = std::max(1, lane * width / bands);
            const int right = (lane + 1) * width / bands;
            for (int x = left; x < right; x += probe_step) {
                if (rgb_distance(old[x], old[x - 1]) < 72 || rgb_distance(now[x], now[x - 1]) < 72) continue;
                if (rgb_distance(old[x], now[x]) <= 12 && rgb_distance(old[x - 1], now[x - 1]) <= 25) ++edges;
            }
        }
        if (edges >= 3 && ++stationary_rows >= 3) return true;
    }
    return false;
}

Candidate verify(const std::vector<RowEntry>& a, const std::vector<RowEntry>& b, int top, int bottom,
                 int dy, int min_overlap, int predicted, const Frame& frame_a, const Frame& frame_b, unsigned active,
                 bool require_exact_body = false) {
    const int start = std::max(top, top - dy);
    const int end = std::min(bottom, bottom - dy);
    if (end - start < min_overlap) return {};
    int matching_detail = 0, differing_detail = 0, differing_rows = 0;
    for (int y = start; y < end; ++y) {
        const auto& first = a[y + dy];
        const auto& second = b[y];
        if (first.key == second.key) {
            if (first.textured && second.textured) ++matching_detail;
        } else {
            ++differing_rows;
            if (first.textured || second.textured) ++differing_detail;
        }
    }
    if (require_exact_body && (differing_rows || matching_detail < 12)) return {};
    if (matching_detail < 3 || differing_rows > std::max(2, (end - start) / 7) ||
        differing_detail > std::max(2, matching_detail / 3)) return {};

    double exact_error = 0;
    if (differing_rows) {
        const int width = scrollbar_start(frame_a.image.width());
        int probes = 0;
        for (int y = start; y < end; ++y) {
            if (a[y + dy].key == b[y].key) continue;
            const auto from = frame_a.image.row(y + dy);
            const auto to = frame_b.image.row(y);
            for (int lane = 0; lane < bands; ++lane) {
                if (!(active & (1u << lane))) continue;
                for (int x = (lane * width) / bands; x < ((lane + 1) * width) / bands; x += 2) {
                    exact_error += rgb_distance(from[x], to[x]);
                    ++probes;
                }
            }
        }
        if (probes) exact_error = exact_error / probes * differing_rows / (end - start);
        if (exact_error > 8.0) return {};
    }
    const double texture_error = static_cast<double>(differing_detail) / (matching_detail + differing_detail);
    const double travel_penalty = std::min(1000, std::abs(predicted - dy)) * 0.00001;
    return {dy, exact_error + texture_error + travel_penalty + 0.006 / matching_detail};
}
} // namespace

int scrollbar_start(int width) { return std::max(1, width - std::clamp(width / 18, 10, 42)); }

unsigned document_bands(int width, PanelInsets insets) {
    const int sampled_width = scrollbar_start(width);
    const int right = width - insets.right;
    unsigned mask = 0;
    for (int band = 0; band < bands; ++band)
        if (band * sampled_width / bands >= insets.left && (band + 1) * sampled_width / bands <= right)
            mask |= 1u << band;
    return mask;
}

Frame::Frame(Image pixels) : image(std::move(pixels)), rows(image.height()) {
    sample(0, image.height());
}

Frame::Frame(Image pixels, const Frame& previous, int verified_step) : image(std::move(pixels)), rows(image.height()) {
    const int height = image.height();
    if (previous.image.bounds() != image.bounds() || verified_step <= -height || verified_step >= height) {
        sample(0, height);
        return;
    }
    const int offset = std::max(0, verified_step), target = std::max(0, -verified_step);
    const int overlap = height - std::abs(verified_step);
    std::copy_n(previous.rows.begin() + offset, overlap, rows.begin() + target);
    if (target) sample(0, target);
    else sample(overlap, height);
}

void Frame::sample(int top, int end_row) {
    const int width = scrollbar_start(image.width());
    for (int y = top; y < end_row; ++y) {
        const auto row = image.row(y);
        const auto previous = y ? image.row(y - 1) : nullptr;
        for (int band = 0; band < bands; ++band) {
            const int first = band * width / bands;
            const int end = std::max(first + 1, (band + 1) * width / bands);
            // A band of padding or a straight stroke can span many rows.
            // The center pixel only rejects mismatches. Verify the whole
            // band before reusing its hash, brightness and contrast.
            const int middle = (first + end) / 2;
            if (previous && row[middle] == previous[middle] &&
                !std::memcmp(row + first, previous + first, static_cast<size_t>(end - first) * sizeof(uint32_t))) {
                rows[y][band] = rows[y - 1][band];
                continue;
            }
            uint32_t hash = 2166136261u;
            int sum = 0, low = 1020, high = 0;
            for (int x = first; x < end; ++x) {
                hash = (hash ^ (row[x] & 0xffffffu)) * 16777619u;
                const auto value = luma(row[x]);
                sum += value;
                low = std::min(low, value);
                high = std::max(high, value);
            }
            rows[y][band] = {hash, static_cast<uint16_t>(sum / (end - first)), static_cast<uint16_t>(high - low)};
        }
    }
}

namespace {
std::optional<Match> match_bands(const Frame& a, const Frame& b, Margins locked, int predicted, bool detect_fixed,
                                 unsigned active) {
    const int height = a.image.height();
    const Margins detected = detect_fixed
        ? Margins{fixed_edge(a, b, active, false), fixed_edge(a, b, active, true)} : Margins{};
    const Margins fixed{std::max(locked.top, detected.top), std::max(locked.bottom, detected.bottom)};
    const int top = fixed.top, bottom = height - fixed.bottom;
    const int min_overlap = std::max(min_displacement_overlap, (bottom - top) * 12 / 100);
    const int travel = bottom - top - min_overlap;
    if (travel < 1) return {};
    const auto past = entries(a, active);
    const auto now = entries(b, active);
    std::unordered_map<uint64_t, std::vector<int>> previous_rows;
    previous_rows.reserve(static_cast<size_t>(bottom - top));
    for (int y = top; y < bottom; ++y)
        if (past[y].textured) previous_rows[past[y].key].push_back(y);
    std::vector<int> votes(static_cast<size_t>(2 * travel + 1));
    for (int y = top; y < bottom; ++y) {
        if (!now[y].textured) continue;
        const auto found = previous_rows.find(now[y].key);
        if (found == previous_rows.end()) continue;
        for (auto old_y : found->second) {
            const int delta = old_y - y;
            if (std::abs(delta) <= travel) ++votes[delta + travel];
        }
    }
    std::vector<int> finalists;
    finalists.reserve(votes.size());
    for (int dy = -travel; dy <= travel; ++dy)
        if (votes[dy + travel] >= 3) finalists.push_back(dy);
    const auto consider_count = std::min<size_t>(finalists.size(), 32);
    std::partial_sort(finalists.begin(), finalists.begin() + static_cast<ptrdiff_t>(consider_count), finalists.end(),
        [&](int one, int two) {
            if (votes[one + travel] != votes[two + travel]) return votes[one + travel] > votes[two + travel];
            return std::abs(predicted - one) < std::abs(predicted - two);
        });
    Candidate best;
    for (size_t i = 0; i < consider_count; ++i) {
        const auto checked = verify(past, now, top, bottom, finalists[i], min_overlap, predicted, a, b, active);
        if (checked.score < best.score) best = checked;
    }
    struct ClippedMatch {
        Candidate candidate;
        int overlap_top;
        int incoming_top;
        bool stationary;
    };
    const auto without_header = [&](int dy) -> std::optional<ClippedMatch> {
        int clipped = stationary_divider(a, b, past, now, active, top, bottom, dy);
        bool stationary = clipped > top;
        int incoming_top = clipped;
        if (!stationary) {
            clipped = leading_occlusion(past, now, top, bottom, dy);
            if (clipped == top) return {};
            stationary = dy != 0 && stationary_header(a, b, active, clipped);
            incoming_top = clipped;
            if (!stationary) {
                // A divider that appears in one frame can explain the change at
                // the leading edge. Only an exact body match can confirm it.
                const bool incoming_is_lower = dy >= 0;
                const int current_boundary = clipped + (incoming_is_lower ? 0 : -dy);
                const int previous_boundary = clipped + (incoming_is_lower ? dy : 0);
                const bool current_covered = header_divider(b, active, current_boundary);
                const bool previous_covered = header_divider(a, active, previous_boundary);
                if (current_covered == previous_covered) return {};
                incoming_top = current_covered ? current_boundary : top;
            }
        }
        const int overlap = std::max(min_displacement_overlap, (bottom - clipped) * 12 / 100);
        auto checked = verify(past, now, clipped, bottom, dy, overlap, predicted, a, b, active, !stationary);
        if (!std::isfinite(checked.score)) {
            // A button inside a pinned toolbar can look like its lower rule.
            // Only look farther if the entire prefix is stationary and the
            // remaining article agrees without any mismatched detail rows.
            if (!stationary || detect_fixed || !dy) return {};
            const int boundary = leading_occlusion(past, now, top, bottom, dy);
            if (boundary <= clipped || !std::equal(a.image.row(top), a.image.row(boundary), b.image.row(top))) return {};
            checked = verify(past, now, boundary, bottom, dy, overlap, predicted, a, b, active, true);
            if (!std::isfinite(checked.score)) return {};
            clipped = incoming_top = boundary;
        }
        return ClippedMatch{checked, clipped, incoming_top, stationary};
    };
    const auto accepted = [&](const ClippedMatch& trimmed) {
        const int dy = trimmed.candidate.dy;
        const Margins margins = detect_fixed && trimmed.stationary ? Margins{trimmed.overlap_top, fixed.bottom} : fixed;
        return Match{dy, dy == 0 ? locked : margins, {}, trimmed.overlap_top, trimmed.incoming_top};
    };
    if (std::isfinite(best.score)) {
        // A small step may pass the ordinary match even when some leading rows are covered.
        if (const auto trimmed = without_header(best.dy)) return accepted(*trimmed);
        return Match{best.dy, best.dy == 0 ? locked : fixed, {}};
    }

    std::optional<ClippedMatch> clipped_best;
    for (size_t i = 0; i < consider_count; ++i) {
        const auto trimmed = without_header(finalists[i]);
        if (!trimmed) continue;
        if (clipped_best && std::abs(clipped_best->candidate.dy - trimmed->candidate.dy) > 1) return {};
        if (!clipped_best || trimmed->candidate.score < clipped_best->candidate.score) clipped_best = trimmed;
    }
    if (!clipped_best) return {};
    return accepted(*clipped_best);
}
} // namespace

// The full-row vote can fail when a small object changes many consecutive rows.
// Confirm a projected shift against all document bands and bound the changed area.
bool verify_local_changes(const Frame& a, const Frame& b, Margins known, int dy, unsigned document,
                          std::span<const Rect> overlays) {
    const int start = std::max(known.top, known.top - dy);
    const int bottom = a.image.height() - known.bottom;
    const int end = std::min(bottom, bottom - dy);
    const int lanes = std::popcount(document);
    if (lanes < 6 || end - start < std::max(min_displacement_overlap, (bottom - known.top) * 12 / 100)) return false;
    if (!dy && overlays.empty()) return false;
    const int max_changed = std::min(6, lanes / 2);
    const int comparison_width = scrollbar_start(a.image.width());
    const int max_band_changes = (bottom - known.top) * 3 / 5;
    std::array<int, bands> lane_changes{};
    int compared = 0, different = 0, moving_rows = 0, first = end, last = start;
    unsigned changed_bands = 0;
    for (int y = start; y < end; ++y) {
        const auto& shifted = a.rows[y + dy];
        const auto& current = b.rows[y];
        bool moving_detail = false;
        for (int lane = 0; lane < bands; ++lane) {
            if (!(document & (1u << lane))) continue;
            ++compared;
            if (shifted[lane].hash != current[lane].hash) {
                changed_bands |= 1u << lane;
                if (std::popcount(changed_bands) > max_changed || ++lane_changes[lane] > max_band_changes) return false;
                if (!dy) {
                    const Rect band{lane * comparison_width / bands, y, (lane + 1) * comparison_width / bands, y + 1};
                    if (std::none_of(overlays.begin(), overlays.end(),
                            [&](Rect overlay) { return !intersect(band, overlay).empty(); })) return false;
                }
                ++different;
                continue;
            }
            if (current[lane].range >= 20 && (!dy || current[lane].hash != a.rows[y][lane].hash)) moving_detail = true;
        }
        if (moving_detail) { ++moving_rows; first = std::min(first, y); last = y; }
    }
    return different > 0 && different * 6 <= compared && moving_rows >= 12 && last - first >= (end - start) / 3;
}

namespace {
// When playback fills the height, use the article's typographic lines on either
// side. Two directories may have occasional labels at the same height, so check
// both the common line starts and how much of their ink actually shares a line.
bool shares_text_lines(const Frame& frame, int left_lane, int right_lane, int top, int end) {
    const int width = scrollbar_start(frame.image.width());
    const int left_x = left_lane * width / bands, right_x = right_lane * width / bands;
    int blank_row = -1, first_line = -1, last_line = -1;
    int lines = 0, shared_ink = 0, ink_rows = 0;
    for (int y = top; y < end; ++y) {
        const auto& row = frame.rows[y];
        const bool left_ink = row[left_lane].range >= 20, right_ink = row[right_lane].range >= 20;
        if (!left_ink && !right_ink) {
            const auto pixels = frame.image.row(y);
            blank_row = rgb_distance(pixels[left_x], pixels[right_x]) <= 12 ? y : -1;
            continue;
        }
        ++ink_rows;
        if (left_ink && right_ink) {
            ++shared_ink;
            if (blank_row >= 0 && y - blank_row <= 2) {
                if (!lines) first_line = y;
                ++lines;
                last_line = y;
                blank_row = -1;
            }
        }
    }
    return lines >= 3 && last_line - first_line >= (end - top) / 3 && shared_ink * 5 >= ink_rows * 4;
}

// Test the text around a single changing rectangle. Ordinary full-row votes either lose
// all rows through a playing demo, or take its internal motion as the document's offset.
bool matches_around_patch(const Frame& a, const Frame& b, Margins known, int dy, unsigned document) {
    const int top = std::max(known.top, known.top - dy);
    const int end = a.image.height() - known.bottom - std::max(0, dy);
    if (end - top < min_displacement_overlap) return false;
    unsigned changed = 0;
    int first = end, last = top;
    const int lanes = std::popcount(document);
    for (int y = top; y < end; ++y) {
        unsigned row = 0;
        for (int lane = 0; lane < bands; ++lane)
            if (a.rows[y + dy][lane].hash != b.rows[y][lane].hash) row |= 1u << lane;
        row &= document;
        if (!row) continue;
        changed |= row;
        if (std::popcount(changed) * 5 > lanes * 3) return false;
        first = std::min(first, y);
        last = y;
    }
    if (!changed) return false;
    const unsigned left = document & ((1u << std::countr_zero(changed)) - 1);
    const unsigned right = document & (full_mask << std::bit_width(changed));
    const unsigned middle = document & ~(left | right);
    if (std::popcount(middle) * 5 > lanes * 3) return false;

    // A repeated vertical rule or a panel of solid color cannot vouch for motion.
    const auto supports = [&](unsigned mask, int from, int to, int needed) {
        for (int y = std::max(top + 1, from); y < to; ++y) {
            for (int lane = 0; lane < bands; ++lane) {
                const auto& current = b.rows[y][lane];
                if ((mask & (1u << lane)) && current.range >= 20 && current.hash != b.rows[y - 1][lane].hash &&
                    (!dy || current.hash != a.rows[y][lane].hash)) {
                    if (--needed == 0) return true;
                    break;
                }
            }
        }
        return false;
    };
    if (dy && supports(left, top, end, 4) && supports(right, top, end, 4)) return true;
    // Only the immediate neighbours describe the surrounding article. Labels in a
    // distant directory can stand still even when the entire central pane scrolls.
    const unsigned left_edge = std::bit_floor(left);
    const unsigned right_edge = right & (0u - right); // lowest set band
    if ((last - first + 1) * 4 <= (end - top) * 3 && supports(middle, top, first, 2) &&
        supports(middle, last + 1, end, 2) && supports(left_edge | right_edge, first, last + 1, 3)) return true;
    if (dy || !left_edge || !right_edge) return false;
    return shares_text_lines(b, std::countr_zero(left_edge), std::countr_zero(right_edge), first, last + 1);
}

std::optional<Match> match_local_changes(const Frame& a, const Frame& b, Margins known, int predicted,
                                         unsigned document, unsigned active, std::span<const Rect> overlays) {
    std::optional<int> best;
    if (verify_local_changes(a, b, known, 0, document, overlays)) best = 0;
    std::array<int, 7> checked{};
    size_t count = 1;
    for (const auto group : {0x00ffu, 0xff00u, 0x000fu, 0x00f0u, 0x0f00u, 0xf000u}) {
        const auto mask = group & document & active;
        if (std::popcount(mask) < 2) continue;
        const auto candidate = match_bands(a, b, known, predicted, false, mask);
        if (!candidate) continue;
        const int dy = candidate->displacement;
        const auto end = checked.begin() + static_cast<ptrdiff_t>(count);
        if (std::find(checked.begin(), end, dy) != end) continue;
        checked[count++] = dy;
        if (!verify_local_changes(a, b, known, dy, document, overlays) &&
            !(dy && matches_around_patch(a, b, known, dy, document))) continue;
        if (best && *best != dy) return {};
        best = dy;
    }
    if (best) return Match{*best, known, {}};
    return {};
}
} // namespace

// A shadow at the bottom of a pinned bar can tint the old leading
// lines. On a prepend the new frame sees those lines farther from
// the bar. Verify the old edge against that view before copying it.
Rect revealed_header_rows(const Frame& old, const Frame& incoming, const Match& match, PanelInsets panels) {
    const int top = match.fixed.top, distance = -match.displacement;
    const int end = old.image.height() - match.fixed.bottom - distance;
    const int limit = top + std::clamp(top / 4, 8, 40);
    // A newly observed directory may be excluded from an optional
    // repair. For a blocked join trust only previously confirmed sides.
    if (match.incoming_top <= top) {
        if (const auto& menu = match.panels[0]; menu && !menu->tentative)
            panels.left = std::max(panels.left, menu->first);
        if (const auto& menu = match.panels[1]; menu && !menu->tentative)
            panels.right = std::max(panels.right, old.image.width() - menu->last);
    }
    const int left = panels.left, right = old.image.width() - panels.right;
    if (top < 16 || distance <= 0 || end < limit + 48 || left < 0 || right > old.image.width() ||
        right - left < 128 || old.image.bounds() != incoming.image.bounds() ||
        match.incoming_top > limit || match.incoming_top != match.overlap_top) return {};

    int polarity = 0, last = top, broad_rows = 0, low = 1020, high = 0;
    int run = 0, longest = 0, strength = 0;
    const auto mask = document_bands(old.image.width(), panels);
    for (int y = top; y < limit + 6; ++y) {
        const auto* before = old.image.row(y);
        const auto* after = incoming.image.row(y + distance);
        if (std::equal(before + left, before + right, after + left)) continue;
        if (y >= limit) return {};
        int changed = 0;
        for (int x = left; x < right; ++x) {
            if (before[x] == after[x]) continue;
            if ((before[x] ^ after[x]) & 0xff000000u) return {};
            for (int bit : {0, 8, 16}) {
                const int diff = static_cast<int>((before[x] >> bit) & 255u) -
                                 static_cast<int>((after[x] >> bit) & 255u);
                if (!diff) continue;
                if (!polarity) polarity = diff < 0 ? -1 : 1;
                strength = std::max(strength, polarity * diff);
                if (polarity * diff < 0 || polarity * diff > (y < (top + limit) / 2 ? 2 : 1)) return {};
            }
            low = std::min(low, luma(after[x]));
            high = std::max(high, luma(after[x]));
            ++changed;
        }
        broad_rows += changed >= std::clamp((right - left) / 40, 4, 24);
        run = last == y ? run + 1 : 1;
        longest = std::max(longest, run);
        last = y + 1;
    }
    // Very short traces of a one-level tint can be cleaned on a
    // normal match. They never authorize an otherwise blocked join.
    const bool small = match.incoming_top <= top && strength == 1 && longest >= 3;
    if (broad_rows < (small ? 2 : 4) || high - low < 4 * 24 || last < match.incoming_top ||
        !stationary_header(old, incoming, mask, top)) return {};
    // An actual new divider on the incoming side may cover rows that
    // have never been visible in the old frame.
    for (int y = top + 1; y <= limit; ++y)
        if (header_divider(incoming, mask, y)) return {};
    const auto proof = measure_motion(old.image, incoming.image, incoming.image.bounds(), match.displacement);
    if (proof.dy != match.displacement || !proof.spans_article || !proof.spans_overlap) return {};
    return {left, top + distance, right, last + distance};
}

Margins stationary_margins(const Frame& a, const Frame& b) {
    const auto active = active_bands(a, b);
    return {fixed_edge(a, b, active, false), fixed_edge(a, b, active, true)};
}

std::optional<Match> match(const Frame& a, const Frame& b, Margins locked, int predicted, bool detect_fixed,
                           PanelInsets insets, std::span<const Rect> overlays) {
    const auto active = active_bands(a, b);
    if (!active) return Match{0, locked, {}};
    const auto document_mask = document_bands(a.image.width(), insets);
    if (a.image.width() >= 160 && std::popcount(active & document_mask) * 5 <= std::popcount(document_mask) * 3 &&
        matches_around_patch(a, b, locked, 0, document_mask)) return Match{0, locked, {}, 0, 0, true};
    if (auto result = match_bands(a, b, locked, predicted, detect_fixed, active)) {
        result->panels = detect_panels(a, b, result->clean_margins(), result->displacement);
        return result;
    }
    if (a.image.width() < 160) return {};
    if (insets.left || insets.right) {
        if (const auto document = document_bands(a.image.width(), insets) & active; document && document != active) {
            auto result = match_bands(a, b, locked, predicted, detect_fixed, document);
            if (result && body_matches(a, b, result->clean_margins(), result->displacement, insets)) {
                result->panels = detect_panels(a, b, result->clean_margins(), result->displacement);
                return result;
            }
        } else if (!document && body_matches(a, b, locked, 0, insets)) {
            return Match{0, locked, {}};
        }
    }
    // A moving highlight or independent scroll in a sidebar can spoil full-row votes.
    // Recover a candidate inside the document, then confirm both its sidebars and its body.
    unsigned attempted = active;
    for (const auto mask : {0x0ff0u, 0x03c0u, 0x07ffu, 0xffe0u}) {
        const auto interior = active & mask;
        if (!interior || interior == attempted || interior == active) continue;
        attempted = interior;
        auto result = match_bands(a, b, locked, predicted, detect_fixed, interior);
        if (!result) continue;
        result->panels = detect_panels(a, b, result->clean_margins(), result->displacement);
        if (result->panels[0] || result->panels[1]) return result;
    }
    Margins known = locked;
    if (detect_fixed) {
        known.top = std::max(known.top, fixed_edge(a, b, active, false));
        known.bottom = std::max(known.bottom, fixed_edge(a, b, active, true));
    }
    return match_local_changes(a, b, known, predicted, document_mask, active, overlays);
}

std::optional<int> infer_blank_displacement(const Frame& a, const Frame& b, Margins locked, int predicted,
                                            PanelInsets insets, bool continuing) {
    if (!predicted) return {};
    const auto& upper = predicted > 0 ? a.image : b.image;
    const auto& lower = predicted > 0 ? b.image : a.image;
    const int top = locked.top, bottom = upper.height() - locked.bottom;
    const int body = bottom - top;
    const int left = insets.left, right = upper.width() - insets.right;
    const int minimum = std::max(min_displacement_overlap, body * 12 / 100);
    const int speed = std::abs(predicted);
    if (right - left < upper.width() * 3 / 10 || speed > body - minimum) return {};
    const uint32_t background = upper.row(bottom - 1)[left];
    const auto uniform = [&](const uint32_t* row) {
        return std::all_of(row + left, row + right, [background](uint32_t pixel) { return pixel == background; });
    };
    // Only the trailing and leading runs of the same solid fill can overlap without
    // cutting into print. Inspect original pixels, including narrow glyphs and rules.
    int tail = 0, head = 0;
    while (tail < body && uniform(upper.row(bottom - 1 - tail))) ++tail;
    while (head < body && uniform(lower.row(top + head))) ++head;
    const int overlap = std::min(tail, head);
    if (overlap < minimum || head == body || tail == body) return {};
    const int distance = std::max(speed, body - overlap);
    // A wider speed correction needs confirmed motion on both sides of the gap
    // in the same direction at the edge of the assembled document.
    if (!continuing && std::abs(distance - speed) > std::max(9, speed / 4)) return {};
    return predicted > 0 ? distance : -distance;
}

void clean_scrollbar(uint32_t* stored, const uint32_t* incoming, int width, int& polarity) {
    const int start = scrollbar_start(width);
    if (width <= start || !std::memcmp(stored + start, incoming + start, static_cast<size_t>(width - start) * sizeof(uint32_t)))
        return;
    // An animated object away from the right edge cannot be repaired as a scrollbar.
    int start_diff = -1, end_diff = -1;
    int edges_a = 0, edges_b = 0, brightness = 0;
    int low_a = 1020, low_b = 1020, high_a = 0, high_b = 0;
    for (int x = std::max(1, start); x < width; ++x) {
        if (rgb_distance(stored[x], incoming[x]) > 12) {
            if (start_diff < 0) start_diff = x;
            end_diff = x;
            brightness += luma(stored[x]) - luma(incoming[x]);
        }
        edges_a += rgb_distance(stored[x], stored[x - 1]);
        edges_b += rgb_distance(incoming[x], incoming[x - 1]);
    }
    if (start_diff < start || end_diff <= start_diff || end_diff - start_diff >= std::min(16, width - start - 1)) return;
    // A narrow tail can belong to an overlay that also covers the document.
    if (start_diff == start && rgb_distance(stored[start - 1], incoming[start - 1]) > 12) return;
    for (int x = start_diff; x <= end_diff; ++x) {
        const auto a = luma(stored[x]), b = luma(incoming[x]);
        low_a = std::min(low_a, a); high_a = std::max(high_a, a);
        low_b = std::min(low_b, b); high_b = std::max(high_b, b);
    }
    bool covered = false;
    if (std::min(edges_a, edges_b) <= 8 && std::abs(edges_a - edges_b) > 32) {
        covered = edges_a > edges_b;
        polarity = std::clamp(polarity + ((brightness > 0) == covered ? 1 : -1), -48, 48);
    } else if (const auto contrast = (high_a - low_a) - (high_b - low_b); std::abs(contrast) > 72) {
        // Where the thumb straddles text and background, the blended copy has lower
        // contrast within the changing run, even if its average brightness went up.
        covered = contrast < 0;
    } else if (std::abs(polarity) >= 3) {
        covered = polarity > 0 ? brightness > 24 : brightness < -24;
    } else if (std::abs(edges_a - edges_b) > 40) {
        covered = edges_a > edges_b;
    }
    if (covered) std::copy(incoming + start_diff, incoming + end_diff + 1, stored + start_diff);
}

} // namespace wsnip::scroll_detail
