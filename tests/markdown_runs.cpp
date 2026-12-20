#include "core/markdown_runs.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using namespace wsnip;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void parse_markdown_blocks() {
    const std::wstring sample =
        L"## Summary\r\n"
        L"\r\n"
        L"Use **bold** and `inline_code` safely.\n"
        L"- First **item**\n"
        L"  - Nested `code`\n"
        L"```cpp\n"
        L"int x = 1;\n"
        L"```\n"
        L"Unclosed **bold and `code";
    const auto lines = parse_result_markdown(sample);
    check(lines.size() == 7, "Parse heading, blank, paragraph, two bullets, code line, and trailing streaming paragraph");
    check(lines[0].kind == MarkdownLineKind::Heading && lines[0].spans.size() == 1 && lines[0].spans[0].text == L"Summary",
          "Parse ## heading");
    check(lines[1].kind == MarkdownLineKind::Blank, "Preserve blank line");
    check(lines[2].kind == MarkdownLineKind::Paragraph && lines[2].spans.size() == 5 &&
              lines[2].spans[1].kind == MarkdownSpanKind::Bold && lines[2].spans[1].text == L"bold" &&
              lines[2].spans[3].kind == MarkdownSpanKind::InlineCode && lines[2].spans[3].text == L"inline_code",
          "Parse mixed plain, bold, and inline code spans");
    check(lines[3].kind == MarkdownLineKind::Bullet && lines[3].indent == 0 &&
              lines[3].spans[1].kind == MarkdownSpanKind::Bold,
          "Parse top-level bullet");
    check(lines[4].kind == MarkdownLineKind::Bullet && lines[4].indent == 1 &&
              lines[4].spans[1].kind == MarkdownSpanKind::InlineCode,
          "Parse indented bullet");
    check(lines[5].kind == MarkdownLineKind::CodeLine && lines[5].code == L"int x = 1;",
          "Parse fenced code block line");
    check(lines[6].kind == MarkdownLineKind::Paragraph && lines[6].spans.size() == 1 &&
              lines[6].spans[0].kind == MarkdownSpanKind::Plain &&
              lines[6].spans[0].text == L"Unclosed **bold and `code",
          "Keep half-closed streaming delimiters intact as plain text");
}
} // namespace

int main() {
    try {
        parse_markdown_blocks();
        std::puts("Markdown runs parser tests passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
