#include "core/markdown_runs.hpp"

#include <algorithm>

namespace wsnip {
namespace {

std::wstring_view drop_leading_ws(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    return s;
}

std::wstring_view trim_spaces(std::wstring_view s) {
    while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.remove_suffix(1);
    return s;
}

std::wstring_view strip_heading_prefix(std::wstring_view s) {
    size_t hashes = 0;
    while (hashes < s.size() && hashes < 4 && s[hashes] == L'#') ++hashes;
    if (hashes == 0 || hashes >= s.size() || s[hashes] != L' ') return {};
    return trim_spaces(s.substr(hashes + 1));
}

std::wstring_view strip_bullet_prefix(std::wstring_view s) {
    if (s.starts_with(L"- ") || s.starts_with(L"* ") || s.starts_with(L"\u2022 ")) return s.substr(2);
    return {};
}

std::vector<MarkdownSpan> parse_inline(std::wstring_view line) {
    std::vector<MarkdownSpan> spans;
    std::wstring plain;
    const auto flush = [&] {
        if (!plain.empty()) {
            spans.push_back({MarkdownSpanKind::Plain, std::move(plain)});
            plain.clear();
        }
    };
    for (size_t i = 0; i < line.size();) {
        if (line[i] == L'`') {
            const auto close = line.find(L'`', i + 1);
            if (close != line.npos && close > i + 1) {
                flush();
                spans.push_back({MarkdownSpanKind::InlineCode, std::wstring(line.substr(i + 1, close - i - 1))});
                i = close + 1;
                continue;
            }
        } else if (line[i] == L'*' && i + 1 < line.size() && line[i + 1] == L'*') {
            const auto close = line.find(L"**", i + 2);
            if (close != line.npos && close > i + 2) {
                flush();
                spans.push_back({MarkdownSpanKind::Bold, std::wstring(line.substr(i + 2, close - i - 2))});
                i = close + 2;
                continue;
            }
        }
        plain.push_back(line[i]);
        ++i;
    }
    flush();
    return spans;
}

} // namespace

std::vector<MarkdownLine> parse_result_markdown(std::wstring_view raw) {
    std::vector<MarkdownLine> out;
    bool in_code_block = false;
    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = start;
        while (end < raw.size() && raw[end] != L'\n' && raw[end] != L'\r') ++end;
        const auto line = raw.substr(start, end - start);
        size_t next = end;
        if (next < raw.size()) {
            if (raw[next] == L'\r' && next + 1 < raw.size() && raw[next + 1] == L'\n') next += 2;
            else ++next;
        }
        const auto lead_trimmed = drop_leading_ws(line);
        if (lead_trimmed.starts_with(L"```")) {
            in_code_block = !in_code_block;
        } else if (in_code_block) {
            out.push_back({MarkdownLineKind::CodeLine, 0, {}, std::wstring(line)});
        } else if (lead_trimmed.empty()) {
            out.push_back({MarkdownLineKind::Blank, 0, {}, {}});
        } else if (const auto heading = strip_heading_prefix(lead_trimmed); !heading.empty()) {
            out.push_back({MarkdownLineKind::Heading, 0, parse_inline(heading), {}});
        } else if (const auto bullet = strip_bullet_prefix(lead_trimmed); !bullet.empty()) {
            int spaces = 0;
            for (const wchar_t ch : line) {
                if (ch == L' ') ++spaces;
                else if (ch == L'\t') spaces += 2;
                else break;
            }
            out.push_back({MarkdownLineKind::Bullet, std::min(2, spaces / 2), parse_inline(bullet), {}});
        } else {
            out.push_back({MarkdownLineKind::Paragraph, 0, parse_inline(line), {}});
        }
        if (end == raw.size()) break;
        start = next;
    }
    return out;
}

} // namespace wsnip
