#include "core/sensitive_text.hpp"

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
    std::wregex card{LR"((?:^|[^0-9])((?:[0-9]{4}[ -]?){3}[0-9]{4,7})(?![0-9]))"};
    std::wregex phone{LR"((?:^|[^0-9])((?:\+?86[ -]?)?1[3-9][0-9][ -]?[0-9]{4}[ -]?[0-9]{4})(?![0-9]))"};
    std::wregex ipv4{LR"((?:^|[^0-9.])((?:(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])\.){3}(?:25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9]))(?![0-9.]))"};
};

Match span(const std::wsmatch& hit, size_t group) {
    const auto first = static_cast<size_t>(hit.position(group));
    return {first, first + static_cast<size_t>(hit.length(group))};
}

struct Inspection {
    std::wstring text;
    std::vector<Match> hits;
};

Inspection inspect(const OcrLine& line, std::unordered_set<std::wstring>& email_names) {
    static const Rules rules;
    Inspection result{normalize(line.text), {}};
    const auto& text = result.text;
    if (text.size() < 6) return result;
    const auto add = [&](const std::wregex& rule, size_t group, bool ip = false) {
        for (auto it = std::wsregex_iterator(text.begin(), text.end(), rule); it != std::wsregex_iterator(); ++it) {
            const auto match = span(*it, group);
            const auto token = std::wstring_view(text).substr(match.first, match.end - match.first);
            if (!ip || (token != L"127.0.0.1" && token != L"0.0.0.0")) result.hits.push_back(match);
        }
    };
    add(rules.key, 0);
    add(rules.id, 1);
    add(rules.card, 1);
    add(rules.phone, 1);
    add(rules.ipv4, 1, true);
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

std::vector<Rect> sensitive_text_boxes(std::span<const OcrLine> lines, Rect image, std::stop_token stop) {
    std::unordered_set<std::wstring> emails;
    std::vector<Inspection> inspections;
    inspections.reserve(lines.size());
    for (const auto& line : lines) {
        if (stop.stop_requested()) return {};
        inspections.push_back(inspect(line, emails));
    }
    std::vector<Rect> boxes;
    for (size_t index = 0; index < lines.size(); ++index) {
        if (stop.stop_requested()) return {};
        auto& inspection = inspections[index];
        if (!emails.empty()) find_email_echoes(inspection, emails);
        if (inspection.hits.empty()) continue;
        const auto& line = lines[index];
        const auto spans = word_spans(line, inspection.text);
        for (const auto match : inspection.hits) {
            Rect ink;
            for (size_t word = 0; word < spans.size(); ++word) {
                if (spans[word].first < match.end && match.first < spans[word].end)
                    ink = unite(ink, line.words[word].bounds);
            }
            if (ink.empty()) ink = line.bounds;
            if (ink.empty()) continue;
            add_box(boxes, intersect({ink.left - 3, ink.top - 2, ink.right + 3, ink.bottom + 2}, image));
        }
    }
    return boxes;
}

} // namespace wsnip
