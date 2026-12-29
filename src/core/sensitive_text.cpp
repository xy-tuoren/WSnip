#include "core/sensitive_text.hpp"

#include <cwctype>
#include <regex>
#include <string_view>
#include <unordered_set>

namespace wsnip {
namespace {
struct Match {
    size_t first;
    size_t end;
};

bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool letter(wchar_t c) { return c >= L'a' && c <= L'z'; }
bool email_character(wchar_t c) {
    return digit(c) || letter(c) || std::wstring_view(L"._%+@©®-").find(c) != std::wstring_view::npos;
}

std::wstring normalize(std::wstring_view text) {
    std::wstring result(text);
    for (auto& c : result) {
        if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;
        if (c == 0x3000 || c == 0xa0) c = L' ';
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    }
    return result;
}

struct Rules {
    std::wregex key{LR"(\b(?:sk-(?:proj-|ant-|live-|test-)?[a-z0-9_-]{14,}|gh[pousr]_[a-z0-9]{18,}|github_pat_[a-z0-9_]{18,}|akia[a-z0-9]{16}|aiza[a-z0-9_-]{28,}|xox[baprs]-[a-z0-9-]{10,}|bearer\s+[a-z0-9._-]{16,}|eyj[a-z0-9_-]{10,}\.[a-z0-9_-]{10,}\.[a-z0-9_-]{10,}))"};
    std::wregex email{LR"(([a-z0-9._%+-]+)\s?@\s?[a-z0-9-]+(?:\s?\.\s?[a-z0-9-]+)*\s?\.\s?[a-z]{2,})"};
    std::wregex confused_email{LR"((?:^|[^a-z0-9._%+-])([a-z0-9._%+-]{2,}?)\s?[0oq©®]\s?(?:gmail|googlemail|outlook|hotmail|yahoo|icloud|qq|foxmail|163|126|yeah|sina|sohu|aliyun|protonmail|proton)\s?\.\s?(?:com|cn|net|me)(?:\.cn)?\b)"};
    std::wregex id{LR"((?:^|[^0-9])([1-9][0-9]{5}(?:19|20)[0-9]{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12][0-9]|3[01])[0-9]{3}[0-9x])(?![0-9]))"};
    std::wregex card{LR"((?:^|[^0-9])((?:[0-9]{4}[ .-]?){3}[0-9]{4,7})(?![0-9]))"};
    std::wregex phone{LR"((?:^|[^0-9])((?:\+?86[ -]?)?1[3-9][0-9][ -]?[0-9]{4}[ -]?[0-9]{4})(?![0-9]))"};
    std::wregex ipv4{LR"((?:^|[^0-9.])((?:(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])[.,]){3}(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9]))(?![0-9.]))"};
};

Match span(const std::wsmatch& hit, size_t group) {
    const auto first = static_cast<size_t>(hit.position(group));
    return {first, first + static_cast<size_t>(hit.length(group))};
}

struct Inspection {
    std::wstring text;
    std::vector<Match> hits;
    bool localhost{};
    bool loopback_reading{};
};

// Windows OCR sometimes emits each dot or dash as a separate word. Fold
// spaces around numeric separators only, retaining the original word offsets
// so a match does not redact an entire line of unrelated text.
void find_numbers(Inspection& line, const Rules& rules) {
    const auto& text = line.text;
    if (std::ranges::none_of(text, digit)) return;
    std::wstring joined;
    std::vector<size_t> offsets;
    joined.reserve(text.size());
    offsets.reserve(text.size());
    const auto separator = [](wchar_t c) {
        switch (c) {
        case L'.': case L'。': case L'·': return L'.';
        case L',': return L',';
        case L'-': case L'—': case L'–': case L'−': case L'一': return L'-';
        default: return wchar_t{};
        }
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const auto source = i;
        wchar_t c = text[i];
        if (const auto sep = separator(c)) {
            auto left = joined.size(), right = i + 1;
            while (left && joined[left - 1] == L' ') --left;
            while (right < text.size() && text[right] == L' ') ++right;
            if (left && right < text.size() && digit(joined[left - 1]) && digit(text[right])) {
                joined.resize(left);
                offsets.resize(left);
                c = sep;
                i = right - 1;
            }
        }
        joined.push_back(c);
        offsets.push_back(source);
    }
    const auto add = [&](const std::wregex& rule, bool ip = false) {
        for (auto it = std::wsregex_iterator(joined.begin(), joined.end(), rule); it != std::wsregex_iterator(); ++it) {
            const auto match = span(*it, 1);
            const Match original{offsets[match.first], offsets[match.end - 1] + 1};
            if (ip) {
                auto token = joined.substr(match.first, match.end - match.first);
                // A decimal point may be recognized as a comma. Keep plain
                // comma lists out and preserve commas between two full IPs.
                if (token.find(L'.') == token.npos) continue;
                std::replace(token.begin(), token.end(), L',', L'.');
                if (token == L"127.0.0.1" || token == L"0.0.0.0") continue;
            }
            line.hits.push_back(original);
        }
    };
    add(rules.id);
    add(rules.card);
    add(rules.phone);
    add(rules.ipv4, true);
}

std::wstring compact_text(std::wstring token) {
    std::erase(token, L' ');
    for (auto& c : token) {
        if (c == L'。' || c == L'·') c = L'.';
        if (c == L'−' || c == L'—' || c == L'–' || c == L'一') c = L'-';
    }
    return token;
}

bool key_prefix(std::wstring_view token) {
    return token.starts_with(L"sk-") || token.starts_with(L"ghp_") || token.starts_with(L"github_pat_") ||
           token.starts_with(L"akia") || token.starts_with(L"aiza") || token.starts_with(L"xox");
}

// Word breaks can occur in the middle of a digit group or domain. Only
// rejoin a single field. The ordinary rules still handle inline labels.
bool compact_field(Inspection& line, const Rules& rules) {
    if (line.text.size() > 80) return false;
    auto token = compact_text(line.text);
    if (token.find(L'@') != token.npos) {
        // In a short alphabetic suffix, accept a single OCR substitution
        // only if the resulting address still passes the whole-field rule.
        const auto dot = token.rfind(L'.');
        if (dot != token.npos && token.size() - dot <= 7) {
            const auto suffix = std::wstring_view(token).substr(dot + 1);
            if (std::ranges::count_if(suffix, digit) == 1 && std::ranges::any_of(suffix, letter)) {
                for (size_t i = dot + 1; i < token.size(); ++i) {
                    if (token[i] == L'0') token[i] = L'o';
                    if (token[i] == L'1') token[i] = L'l';
                }
            }
        }
        return std::regex_match(token, rules.email);
    }
    if (std::regex_match(token, rules.key) || std::regex_match(token, rules.id)) return true;
    // Accept OCR letter substitutions only with the full structure of a
    // printed card or identity number, never inside general prose.
    const bool card = token.size() == 19 && token[4] == L'-' && token[9] == L'-' && token[14] == L'-';
    if ((card || token.size() == 18) && std::ranges::count_if(token, digit) >= (card ? 10 : 13)) {
        auto corrected = token;
        for (auto& c : corrected) {
            if (c == L'o') c = L'0';
            else if (c == L'i' || c == L'l') c = L'1';
        }
        if (corrected != token && std::regex_match(corrected, card ? rules.card : rules.id)) return true;
    }
    if (!std::ranges::all_of(token, [](wchar_t c) { return digit(c) || c == L'.' || c == L',' || c == L'-'; }))
        return false;
    if (std::regex_match(token, rules.ipv4)) {
        const bool address = token.find(L'.') != token.npos;
        std::replace(token.begin(), token.end(), L',', L'.');
        line.loopback_reading = token.starts_with(L"127.") && token.ends_with(L".1");
        line.localhost = token == L"127.0.0.1";
        return address && !line.localhost && token != L"0.0.0.0";
    }
    if (token.size() == 13 && token[0] == L'1') {
        for (const auto offset : {3, 8})
            if (token[offset] == L'.' || token[offset] == L',') token[offset] = L'-';
    }
    return std::regex_match(token, rules.phone) || std::regex_match(token, rules.card);
}

// In monospace fonts the OCR engine sometimes returns four independent
// lines for a single printed card. Retain the original observations. Only
// add a complete field with matching baselines and small horizontal gaps.
std::vector<OcrLine> join_field_fragments(std::span<const OcrLine> lines, std::stop_token stop) {
    std::vector<OcrLine> joined;
    int budget = 64;
    for (const auto& line : lines) {
        if (stop.stop_requested() || !budget) break;
        const auto row = line.bounds;
        if (row.empty() || row.height() > 60 || row.width() > 900 || line.text.size() > 60) continue;
        auto text = compact_text(normalize(line.text));
        const bool card = text.size() == 4 && std::ranges::all_of(text, digit);
        const auto at = text.find(L'@');
        const bool email = at != text.npos && at > 0 && at + 2 < text.size() && text.find(L'.', at) == text.npos &&
                           std::ranges::all_of(text, email_character);
        if (!card && !email && (!key_prefix(text) || text.size() >= 17)) continue;
        --budget;
        Rect field = row;
        for (int piece = 1; piece < (card ? 4 : 6); ++piece) {
            const OcrLine* next = nullptr;
            int distance = row.height() * 3 / 2 + 1;
            for (const auto& candidate : lines) {
                const auto box = candidate.bounds;
                const int gap = box.left - field.right;
                if (box.empty() || gap < -row.height() / 4 || gap >= distance ||
                    box.height() * 2 < row.height() || box.height() > row.height() * 2 ||
                    std::abs((box.top - row.top) + (box.bottom - row.bottom)) > row.height() * 2 / 3 ||
                    box.right <= field.right || box.right - row.left > 1100) continue;
                next = &candidate;
                distance = gap;
            }
            if (!next || next->text.size() > 60) break;
            auto part = compact_text(normalize(next->text));
            if (part.empty() || text.size() + part.size() > 80) break;
            if (email) {
                // A detached top-level domain still needs a visible dot.
                if (distance <= row.height() / 2 && part.size() >= 3 && part.size() <= 8 && part.front() == L'.' &&
                    std::ranges::all_of(std::wstring_view(part).substr(1), letter))
                    joined.push_back({unite(field, next->bounds), text + part});
                break;
            }
            if (card && (part.size() != 4 || !std::ranges::all_of(part, digit))) break;
            if (!card && !std::ranges::all_of(part, [](wchar_t c) {
                    return digit(c) || letter(c) || c == L'-' || c == L'_';
                })) break;
            text += part;
            field = unite(field, next->bounds);
        }
        if ((card && text.size() == 16) || (!email && !card && text.size() >= 17))
            joined.push_back({field, std::move(text)});
    }
    return joined;
}

bool column_gap(const OcrLine& line, size_t a, size_t b) {
    const auto& left = line.words[a];
    const auto& right = line.words[b];
    // Printed cards use a larger gap between groups of four.
    const bool group = std::ranges::all_of(left.text, digit) && std::ranges::all_of(right.text, digit);
    return right.bounds.left - left.bounds.right > std::max(6, line.bounds.height() * (group ? 2 : 1));
}

bool email_separator(wchar_t c) {
    return std::wstring_view(L".。·．+＋-－_＿@＠").find(c) != std::wstring_view::npos;
}

Inspection inspect(const OcrLine& line, std::unordered_set<std::wstring>& email_names) {
    static const Rules rules;
    Inspection result{normalize(line.text), {}};
    const auto& text = result.text;
    if (text.size() < 6) return result;
    const bool email = text.find(L'@') != text.npos && std::regex_search(text, rules.email);
    bool single = true;
    for (size_t i = 1; i < line.words.size(); ++i) {
        const int gap = line.words[i].bounds.left - line.words[i - 1].bounds.right;
        const auto& before = line.words[i - 1].text;
        const auto& after = line.words[i].text;
        const bool separated = email && gap > std::max(3, line.bounds.height() / 4) &&
            (before.empty() || !email_separator(before.back())) && (after.empty() || !email_separator(after.front()));
        if (separated || column_gap(line, i - 1, i)) {
            single = false;
            break;
        }
    }
    if (single && compact_field(result, rules)) result.hits.push_back({0, text.size()});
    if (result.localhost) return result;
    for (auto it = std::wsregex_iterator(text.begin(), text.end(), rules.key); it != std::wsregex_iterator(); ++it)
        result.hits.push_back(span(*it, 0));
    find_numbers(result, rules);
    for (const auto* expression : {&rules.email, &rules.confused_email}) {
        for (auto it = std::wsregex_iterator(text.begin(), text.end(), *expression); it != std::wsregex_iterator(); ++it) {
            result.hits.push_back({span(*it, 1).first, span(*it, 0).end});
            auto name = (*it)[1].str();
            if (name.size() >= 8 || (name.size() >= 5 && std::ranges::any_of(name, digit))) email_names.insert(std::move(name));
        }
    }
    return result;
}

void find_email_echoes(Inspection& line, const std::unordered_set<std::wstring>& names) {
    for (size_t start = 0; start < line.text.size();) {
        if (!email_character(line.text[start])) { ++start; continue; }
        size_t end = start + 1;
        while (end < line.text.size() && email_character(line.text[end])) ++end;
        const auto token = std::wstring_view(line.text).substr(start, end - start);
        const auto domain = token.rfind(L'.');
        if (domain != std::wstring_view::npos && domain + 3 <= token.size() &&
            std::ranges::all_of(token.substr(domain + 1), letter)) {
            for (const auto& name : names) {
                if (!token.starts_with(name) || domain <= name.size()) continue;
                line.hits.push_back({start, end});
                break;
            }
        } else if (std::ranges::any_of(token, digit) && names.contains(std::wstring(token))) {
            line.hits.push_back({start, end});
        }
        start = end;
    }
}

std::vector<Match> word_spans(const OcrLine& line, std::wstring_view text) {
    size_t cursor = 0;
    std::vector<Match> spans;
    spans.reserve(line.words.size());
    for (const auto& word : line.words) {
        const auto normalized = normalize(word.text);
        const auto first = text.find(normalized, cursor);
        if (first == std::wstring_view::npos) return {};
        cursor = first + normalized.size();
        spans.push_back({first, cursor});
    }
    return spans;
}

// On small type Windows may return a word box shifted down by half a
// character. Widen it only when the surrounding pixels fit a single line.
void cover_small_text(Rect& box, OcrPixels image, Rect selection) {
    if (box.height() > 35 || box.width() < 2 * box.height() || box.width() > 1100) return;
    const auto search = intersect({box.left - 8, box.top - box.height(), box.right + 8, box.bottom + box.height()}, selection);
    const auto ink = ocr_ink_bounds(image, search);
    if (!intersect(ink, box).empty() && ink.height() <= 2 * box.height() && 2 * ink.width() >= box.width())
        box = unite(box, ink);
}

// A long number or key can lose its last glyphs in OCR. Follow ink for
// at most two character widths and stop at the first column gap.
void cover_field_end(Rect& box, OcrPixels image, Rect selection) {
    if (box.empty() || box.height() > 64 || box.width() < 4 * box.height() || box.right >= selection.right) return;
    const int limit = std::min(selection.right, box.right + std::min(64, 2 * box.height()));
    const int gap = std::max(4, box.height() / 3);
    const int background = OcrPixels::gray(image.row(box.top)[box.right]);
    int end = box.right;
    for (int x = box.right; x < limit && x - end < gap; ++x) {
        for (int y = box.top; y < box.bottom; ++y) {
            if (std::abs(OcrPixels::gray(image.row(y)[x]) - background) >= 64) {
                end = x + 1;
                break;
            }
        }
    }
    if (end > box.right && (end < limit || limit == selection.right)) box.right = std::min(limit, end + 2);
}

Rect field_search(Rect line, Rect selection) {
    const int margin = std::clamp(line.height() * 2 / 3, 9, 21);
    return intersect({line.left - 36, line.top - margin, line.right + 36, line.bottom + margin}, selection);
}

Rect address_glyphs(OcrPixels image, Rect selection, Rect line, Rect frame,
                    std::wstring_view digits, int threshold) {
    const int base = OcrPixels::gray(image.row(frame.top)[frame.left]);
    std::array<Rect, 15> glyphs{};
    size_t count = 0;
    Rect ink;
    for (int x = frame.left; x < frame.right; ++x) {
        Rect column;
        for (int y = frame.top; y < frame.bottom; ++y) {
            if (std::abs(OcrPixels::gray(image.row(y)[x]) - base) >= threshold)
                column = unite(column, {x, y, x + 1, y + 1});
        }
        if (column.empty()) continue;
        ink = unite(ink, column);
        if (count && glyphs[count - 1].right == x) glyphs[count - 1] = unite(glyphs[count - 1], column);
        else if (count < glyphs.size()) glyphs[count++] = column;
        else return {};
    }
    if (count != digits.size() + 3 || intersect(ink, line).empty()) return {};
    size_t first = 0;
    const auto valid = [&](size_t length) {
        if (!length || length > 3 || first + length > digits.size()) return false;
        const auto group = digits.substr(first, length);
        first += length;
        if (length > 1 && group.front() == L'0') return false;
        // Even with a dropped or confused character the octet has to
        // admit at least one valid reading. For example, 9?9 never does.
        int smallest = 0;
        for (const auto c : group) smallest = smallest * 10 + (c == L'?' ? 0 : c - L'0');
        return smallest <= 255;
    };
    size_t length = 0;
    int dots = 0;
    for (size_t i = 0; i < count; ++i) {
        const auto glyph = glyphs[i];
        if (glyph.height() * 5 <= ink.height() * 2 && glyph.width() * 2 <= ink.height() &&
            glyph.bottom >= ink.bottom - std::max(1, ink.height() / 6)) {
            if (!valid(length)) return {};
            ++dots;
            length = 0;
        } else if (glyph.height() * 2 > ink.height()) ++length;
        else return {};
    }
    return dots == 3 && valid(length) ? intersect(ink.inflated(3), selection) : Rect{};
}

// A missing period can merge two address groups into one number. For a
// short, isolated field require three visible baseline dots and four valid
// groups in the source pixels before trusting an imperfect transcript.
Rect address_from_pixels(OcrPixels image, Rect selection, Rect line, std::wstring_view text, int& budget) {
    if (line.empty() || line.height() > 60 || line.width() > 900 || text.size() > 48) return {};
    int separators = 0, unknown = 0;
    std::wstring digits;
    for (const auto c : text) {
        if (digit(c)) digits.push_back(c);
        else if (c == L'.' || c == L'。' || c == L'·') ++separators;
        else if (!std::iswspace(c)) {
            ++unknown;
            if (c == L'o') digits.push_back(L'0');
            else if (c == L'i' || c == L'l') digits.push_back(L'1');
            else if (letter(c) || c == L'&' || c > 255) digits.push_back(L'?');
        }
    }
    if (digits.size() < 7 || digits.size() > 12 || separators > 3 || unknown > 3 ||
        (separators == 3 && !unknown && text.find(L' ') == text.npos)) return {};

    --budget;
    const auto search = field_search(line, selection);
    const auto frame = ocr_ink_bounds(image, search);
    if (frame.empty() || frame.height() > 95 || frame.width() < frame.height() * 2) return {};
    // A light edge can hide punctuation or connect two adjacent digits.
    // Recheck the same bounded field at both contrasts. Each reading must
    // independently account for all glyphs, three dots and four octets.
    for (const int threshold : {100, 72, 128}) {
        const auto box = address_glyphs(image, selection, line, frame, digits, threshold);
        if (!box.empty()) return box;
    }
    return {};
}

bool padded_number(std::wstring_view text) {
    if (text.size() < 8 || text.size() > 48) return false;
    int separators = 0, length = 0;
    bool padded = false, zero = false;
    for (auto c : text) {
        if (c == L' ') continue;
        if (digit(c)) {
            if (!length) zero = c == L'0';
            else if (zero) padded = true;
            ++length;
        } else if (length && (c == L'.' || c == L'。' || c == L'·' || c == L',')) {
            ++separators;
            length = 0;
        } else return false;
    }
    return padded && length && separators == 3;
}

void add_box(std::vector<Rect>& boxes, Rect candidate) {
    if (candidate.empty()) return;
    for (size_t i = 0; i < boxes.size();) {
        const auto overlap = intersect(boxes[i], candidate);
        const auto area = [](Rect r) { return static_cast<int64_t>(r.width()) * r.height(); };
        if (overlap.empty() || 5 * area(overlap) < 2 * std::min(area(candidate), area(boxes[i]))) {
            ++i;
            continue;
        }
        candidate = unite(candidate, boxes[i]);
        boxes.erase(boxes.begin() + static_cast<ptrdiff_t>(i));
        i = 0;
    }
    boxes.push_back(candidate);
}
} // namespace

OcrTile redaction_detail_tile(OcrTile tile, int engine_limit) {
    const int width = tile.sample.width(), height = tile.sample.height();
    const int longest = std::max(width, height);
    if (!tile.sample.empty() && longest <= 1400 && tile.raster == Point{width, height} &&
        width * height <= 1024 * 1024 && 2 * (longest + tile.border) <= engine_limit)
        tile.raster = {2 * width, 2 * height};
    return tile;
}

std::vector<OcrTile> redaction_field_tiles(std::span<const OcrLine> lines, Rect selection, int engine_limit,
                                           OcrPixels pixels, std::stop_token stop) {
    // A tiny separator can be lost in both full-image passes. Plan every
    // retry against the same time, count and pixel limits.
    if (pixels.data) selection = intersect(selection, pixels.bounds());
    constexpr int border = 12;
    constexpr size_t max_fields = 8;
    const int limit = std::min(4096, engine_limit) - 2 * border;
    int budget = 4 * 1024 * 1024;
    std::vector<OcrTile> fields;
    for (const auto& line : lines) {
        if (stop.stop_requested()) return {};
        if (fields.size() == max_fields) break;
        const auto row = intersect(line.bounds, selection);
        if (row.empty() || row.height() > 48 || row.width() > 1100) continue;
        const auto text = normalize(line.text);
        const auto digits = std::ranges::count_if(text, digit);
        if (digits > 22) continue;
        const bool possible_key = key_prefix(compact_text(text)) || text.starts_with(L"bearer");
        if (digits < 6 && !possible_key && text.find(L'@') == text.npos && (digits < 4 || std::ranges::count_if(text, [](wchar_t c) {
                return c == L'.' || c == L',' || c == L'。' || c == L'·';
            }) < 2)) continue;
        const auto center = handle_point(row, Handle::None);
        if (std::ranges::any_of(fields, [&](const OcrTile& tile) { return tile.sample.contains(center); })) continue;
        const auto crop = field_search(row, selection);
        const int scale = std::clamp(64 / row.height(), 2, 4);
        const Point raster{crop.width() * scale, crop.height() * scale};
        if (std::max(raster.x, raster.y) > limit || raster.x * raster.y > budget) continue;
        budget -= raster.x * raster.y;
        fields.push_back({crop, crop, raster, border});
    }
    if (!pixels.data || fields.empty()) return fields;

    // Large tables keep a single bounded pass. On small forms, reuse the
    // budget of fields already covered end-to-end for a second text size.
    const bool small_form = lines.size() <= 128;
    const auto covered = small_form ? sensitive_text_boxes(lines, selection, stop) : std::vector<Rect>{};
    std::vector<OcrTile> result, alternatives;
    budget = 4 * 1024 * 1024;
    const auto schedule = [&](const OcrTile& tile) {
        const int area = tile.raster.x * tile.raster.y;
        if (area > budget || result.size() == max_fields) return;
        budget -= area;
        result.push_back(tile);
    };
    for (auto field : fields) {
        if (stop.stop_requested()) return {};
        const auto ink = ocr_ink_bounds(pixels, field.sample);
        if (!ink.empty()) {
            // ocr_ink_bounds adds at least four pixels of padding unless
            // clipped. Keep clipped edges and one pixel around every stroke.
            const auto inner = intersect(ink.inflated(-3), ink);
            if (!inner.empty() && intersect(ink.inflated(1), field.sample) == ink.inflated(1) &&
                std::ranges::any_of(covered, [&](Rect box) { return intersect(inner, box) == inner; })) continue;
            const auto close_up = [&](int target) {
                const int scale = std::clamp(target / ink.height(), 2, 6);
                const Point size{ink.width() * scale, ink.height() * scale};
                if (std::max(size.x, size.y) > limit || size.x * size.y > 512 * 1024) return field;
                return OcrTile{ink, ink, size, border};
            };
            const auto primary = close_up(144);
            const auto alternate = close_up(72);
            if (small_form && alternate.sample == primary.sample && alternate.raster != primary.raster)
                alternatives.push_back(alternate);
            field = primary;
        }
        schedule(field);
    }
    for (const auto& alternate : alternatives) schedule(alternate);
    return result;
}

std::vector<Rect> sensitive_text_boxes(std::span<const OcrLine> lines, Rect image,
                                       std::stop_token stop, OcrPixels pixels) {
    if (pixels.data) image = intersect(image, pixels.bounds());
    const auto joined = join_field_fragments(lines, stop);
    const size_t count = lines.size() + joined.size();
    const auto field = [&](size_t i) -> const OcrLine& {
        return i < lines.size() ? lines[i] : joined[i - lines.size()];
    };
    std::unordered_set<std::wstring> emails;
    std::vector<Inspection> inspections;
    std::vector<Rect> localhost, padded;
    inspections.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (stop.stop_requested()) return {};
        const auto& line = field(i);
        inspections.push_back(inspect(line, emails));
        if (inspections.back().localhost) localhost.push_back(line.bounds);
        if (pixels.data && inspections.back().hits.empty() && padded_number(inspections.back().text))
            padded.push_back(line.bounds);
    }
    std::vector<Rect> boxes;
    for (size_t index = 0; index < count; ++index) {
        if (stop.stop_requested()) return {};
        auto& inspection = inspections[index];
        if (!emails.empty()) find_email_echoes(inspection, emails);
        if (inspection.hits.empty()) continue;
        const auto& line = field(index);
        // On fonts with a dotted zero the high-contrast pass can read a
        // different loopback address. Require an explicit local reading at
        // this exact field, never ignore another column or a nonlocal IP.
        if (inspection.loopback_reading && std::ranges::any_of(localhost, [&](Rect box) {
                return box.contains(handle_point(line.bounds, Handle::None)) &&
                       line.bounds.contains(handle_point(box, Handle::None));
            })) continue;
        const auto spans = word_spans(line, inspection.text);
        for (const auto match : inspection.hits) {
            Rect ink;
            bool crosses_columns = false;
            for (size_t word = 0; word < spans.size(); ++word) {
                if (spans[word].first < match.end && match.first < spans[word].end) {
                    if (word && !ink.empty() && column_gap(line, word - 1, word)) crosses_columns = true;
                    ink = unite(ink, line.words[word].bounds);
                }
            }
            if (crosses_columns) continue;
            if (ink.empty()) ink = line.bounds;
            if (ink.empty()) continue;
            // Large Windows OCR boxes can miss the tops and trailing edges
            // of digits. Scale the safety margin in physical pixels, keeping
            // small adjacent text and the selection boundary intact.
            const int dx = ink.height() < 20 ? 3 : std::min(12, (ink.height() + 4) / 5);
            const int dy = ink.height() < 20 ? 2 : std::min(12, (ink.height() + 3) / 4);
            auto box = intersect({ink.left - dx, ink.top - dy, ink.right + dx, ink.bottom + dy}, image);
            if (pixels.data && !box.empty()) {
                cover_small_text(box, pixels, image);
                const auto token = std::wstring_view(inspection.text).substr(match.first, match.end - match.first);
                if (line.bounds.right - box.right <= 2 * box.height() &&
                    (std::ranges::count_if(token, digit) >= 15 || key_prefix(token)))
                    cover_field_end(box, pixels, image);
            }
            add_box(boxes, box);
        }
    }
    int budget = pixels.data ? 32 : 0;
    for (size_t i = 0; budget && i < lines.size(); ++i) {
        if (stop.stop_requested()) return {};
        if (!inspections[i].hits.empty()) continue;
        const auto row = intersect(lines[i].bounds, image);
        const auto center = handle_point(row, Handle::None);
        if (std::ranges::any_of(boxes, [&](Rect box) { return box.contains(center); })) continue;
        auto box = address_from_pixels(pixels, image, row, inspections[i].text, budget);
        if (box.empty()) continue;
        // A second pass that read all four groups with leading zeroes is
        // stronger evidence than guessed characters at the same location.
        if (std::ranges::any_of(padded, [&](Rect field_bounds) {
                return field_bounds.contains(center) && row.contains(handle_point(field_bounds, Handle::None));
            })) continue;
        cover_small_text(box, pixels, image);
        add_box(boxes, box);
    }
    return boxes;
}

} // namespace wsnip
