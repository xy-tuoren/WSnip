#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace wsnip {

enum class MarkdownSpanKind { Plain, Bold, InlineCode };

struct MarkdownSpan {
    MarkdownSpanKind kind{MarkdownSpanKind::Plain};
    std::wstring text;
    bool operator==(const MarkdownSpan&) const = default;
};

enum class MarkdownLineKind { Paragraph, Heading, Bullet, CodeLine, Blank };

struct MarkdownLine {
    MarkdownLineKind kind{MarkdownLineKind::Paragraph};
    int indent{}; // 0..2 for bullets
    std::vector<MarkdownSpan> spans;
    std::wstring code; // used for CodeLine
    bool operator==(const MarkdownLine&) const = default;
};

// Lightweight streaming-safe Markdown line/span parser matching MSnip's ResultMarkdownParser.
std::vector<MarkdownLine> parse_result_markdown(std::wstring_view raw);

} // namespace wsnip
