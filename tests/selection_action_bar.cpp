#include "core/selection_action_bar.hpp"
#include "core/selection_inspection.hpp"

#include <cstdio>
#include <stdexcept>

namespace {
using namespace wsnip;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void sanitization_and_order() {
    const auto def = default_selection_actions();
    check(def.size() == 5 && def[0] == SelectionActionKind::OpenLink && def[2] == SelectionActionKind::Translate,
          "Match MSnip default 5 actions");
    const std::vector<SelectionActionKind> empty;
    check(sanitize_selection_actions(empty) == std::vector{SelectionActionKind::Translate},
          "Fall back to Translate when configured list is empty");
    const std::vector<SelectionActionKind> dupes{
        SelectionActionKind::Search, SelectionActionKind::Translate, SelectionActionKind::Search, SelectionActionKind::Pin};
    check(sanitize_selection_actions(dupes) ==
              std::vector{SelectionActionKind::Search, SelectionActionKind::Translate, SelectionActionKind::Pin},
          "Deduplicate while preserving user order");
    const auto full = full_selection_action_order(dupes);
    check(full.size() == static_cast<size_t>(SelectionActionKind::Count) &&
              full[0] == SelectionActionKind::Search && full[1] == SelectionActionKind::Translate &&
              full[2] == SelectionActionKind::Pin,
          "Full order keeps preferred prefix and appends remaining actions");
}

void urls_and_search() {
    check(detect_selection_url(L"https://github.com/xy-tuoren/WSnip") == L"https://github.com/xy-tuoren/WSnip",
          "Detect standard HTTPS URL");
    check(detect_selection_url(L"「https://example.com/docs?a=1」.") == L"https://example.com/docs?a=1",
          "Strip matching wrappers and trailing punctuation");
    check(detect_selection_url(L"www.microsoft.com/en-us") == L"https://www.microsoft.com/en-us",
          "Upgrade www bare URL to HTTPS");
    check(detect_selection_url(L"openai.com/api") == L"https://openai.com/api",
          "Detect bare common-TLD domain");
    check(detect_selection_url(L"foo.bar").empty(), "Reject code member access");
    check(detect_selection_url(L"user@example.com").empty(), "Reject email addresses");
    check(detect_selection_url(L"https://example.com\nnext").empty(), "Reject multiline strings");

    check(selection_search_url(SelectionSearchEngine::Bing, L"hello   world\n") ==
              L"https://www.bing.com/search?q=hello%20world",
          "Collapse whitespace and encode Bing query");
    check(selection_search_url(SelectionSearchEngine::Google, L"C++ & Rust") ==
              L"https://www.google.com/search?q=C%2B%2B%20%26%20Rust",
          "Percent-encode special query characters for Google");
    check(selection_search_url(SelectionSearchEngine::Baidu, L"麦截").starts_with(L"https://www.baidu.com/s?wd=%E9%BA%A6"),
          "UTF-8 percent-encode CJK query for Baidu");
}

void paths_colors_and_resolution() {
    const auto split1 = split_source_location(LR"(C:\code\WSnip\src\app.cpp:42:8)");
    check(split1.path == LR"(C:\code\WSnip\src\app.cpp)" && split1.location == L":42:8",
          "Split Windows path with line and column");
    const auto split2 = split_source_location(LR"(C:\code\WSnip\README.md#L10-L25)");
    check(split2.path == LR"(C:\code\WSnip\README.md)" && split2.location == L"#L10-L25",
          "Split Windows path with GitHub-style line range");

    check(detect_selection_color(L"#38f").has_value() && detect_selection_color(L"rgb(51, 136, 255)").has_value(),
          "Detect explicit #hex and rgb() color literals");
    check(!detect_selection_color(L"fac36d").has_value(),
          "Do not treat bare 6-hex commit hashes as colors");

    const auto probe = [](std::wstring_view path) -> std::optional<SelectionPathProbe> {
        if (path == LR"(C:\Users\xy\pic.png)") return SelectionPathProbe{false, false, std::wstring(path)};
        if (path == LR"(C:\Users\xy\run.ps1)") return SelectionPathProbe{false, false, std::wstring(path)};
        if (path == LR"(C:\Users\xy\docs)") return SelectionPathProbe{true, false, std::wstring(path)};
        if (path == LR"(C:\Users\xy\notes.txt)") return SelectionPathProbe{false, false, std::wstring(path)};
        return std::nullopt;
    };

    const auto img = detect_selection_local_path(L"~/pic.png", LR"(C:\Users\xy)", probe);
    check(img && img->is_image && !img->is_executable_or_restricted && img->path == LR"(C:\Users\xy\pic.png)",
          "Expand ~/ home prefix and classify local image");
    const auto ps1 = detect_selection_local_path(LR"("C:\Users\xy\run.ps1")", LR"(C:\Users\xy)", probe);
    check(ps1 && ps1->is_executable_or_restricted, "Mark PowerShell script as restricted");
    const auto txt = detect_selection_local_path(LR"(C:\Users\xy\notes.txt:15)", LR"(C:\Users\xy)", probe);
    check(txt && !txt->is_directory && !txt->is_image && txt->source_location == L":15",
          "Resolve file path after stripping source location");
    const auto embedded = detect_selection_local_path(LR"(Error in C:\Users\xy\notes.txt:15 during build)", LR"(C:\Users\xy)", probe);
    check(embedded && embedded->path == LR"(C:\Users\xy\notes.txt)" && embedded->source_location == L":15",
          "Extract embedded local path with line number from prose/compiler output");
    const auto space_probe = [](std::wstring_view path) -> std::optional<SelectionPathProbe> {
        if (path == LR"(C:\Users\xy\My Folder\pic.png)") return SelectionPathProbe{false, false, std::wstring(path)};
        return std::nullopt;
    };
    const auto escaped = detect_selection_local_path(LR"(~/My\ Folder/pic.png)", LR"(C:\Users\xy)", space_probe);
    check(escaped && escaped->is_image && escaped->path == LR"(C:\Users\xy\My Folder\pic.png)",
          "Unescape shell-escaped spaces in local path");
    check(!detect_selection_local_path(LR"(\\server\share\file.txt)", LR"(C:\Users\xy)", probe).has_value(),
          "Block UNC network shares");

    const auto def = default_selection_actions();
    const auto url_actions = resolve_selection_actions(L"https://example.com", def);
    check(url_actions.size() == 4 && url_actions[0].kind == ResolvedActionKind::OpenUrl &&
              url_actions[1].standard == SelectionActionKind::Translate,
          "Inject OpenUrl first and hide OpenPath when text is a URL");

    const auto img_actions = resolve_selection_actions(L"~/pic.png", def, img);
    check(img_actions.size() == 5 && img_actions[0].kind == ResolvedActionKind::OpenFile &&
              img_actions[1].kind == ResolvedActionKind::RevealInExplorer &&
              img_actions[2].kind == ResolvedActionKind::PinImageFile,
          "Promote OpenFile, RevealInExplorer and PinImageFile for local images");

    const auto ps1_actions = resolve_selection_actions(LR"(C:\Users\xy\run.ps1)", def, ps1);
    check(ps1_actions[0].kind == ResolvedActionKind::RevealInExplorer &&
              ps1_actions[1].standard == SelectionActionKind::Translate,
          "Restricted scripts only offer RevealInExplorer, never direct OpenFile");

    const auto color_actions = resolve_selection_actions(L"#3388ff", def);
    check(color_actions[0].kind == ResolvedActionKind::PinColor && color_actions[0].color == 0xff3388ffu,
          "Promote PinColor for explicit hex color literals");
}

void shelf_copy_and_numeric_selections() {
    // Numeric selections are valid bubble triggers while whitespace/symbols/emoji stay filtered.
    for (const wchar_t* sample : {
             L"12-17(+203) \u2192 12-18(+32) \u2192 12-19(+37)", L"0", L"123", L"1234", L"123456",
             L"#6", L"#74", L"2026/12/19", L"18:30", L"1.5.2", L"\u00a51,234.00", L"-3.50%",
             L"+86 138 0000 0000", L"192.168.0.1:8080", L"3+5=8", L"\uff11\uff12\uff13",
             L"\u0661\u0662\u0663", L"\u2460", L"~/a"}) {
        check(is_valid_bubble_selection(sample), "Valid numeric/letter/home selection should pass filter");
        const std::vector<SelectionActionKind> cfg{
            SelectionActionKind::OpenLink, SelectionActionKind::OpenPath,
            SelectionActionKind::Copy, SelectionActionKind::Pin, SelectionActionKind::Shelf};
        const auto resolved = resolve_selection_actions(sample, cfg);
        check(resolved.size() == 3 && resolved[0].standard == SelectionActionKind::Copy &&
                  resolved[1].standard == SelectionActionKind::Pin &&
                  resolved[2].standard == SelectionActionKind::Shelf,
              "Numeric selection keeps standard actions without false URL/color hits");
    }
    for (const wchar_t* rejected : {L"", L"  \n\t", L"---", L"\u2192 (+) %", L"\u00a5",
                                    L"\u2764\ufe0f", L"\ufe0f", L"\u200b"}) {
        check(!is_valid_bubble_selection(rejected), "Whitespace, symbols and invisible chars stay rejected");
    }

    // CopyMenu slot injection follows Copy directly and is never treated as context-injected.
    const std::vector<SelectionActionKind> with_copy_shelf{
        SelectionActionKind::OpenLink, SelectionActionKind::Copy, SelectionActionKind::Shelf};
    const auto resolved = resolve_selection_actions(L"https://example.com", with_copy_shelf);
    const auto slots = expand_selection_bar_slots(resolved);
    check(slots.size() == 4 && slots[0].kind == ResolvedActionKind::OpenUrl &&
              slots[1].kind == ResolvedActionKind::Standard && slots[1].standard == SelectionActionKind::Copy &&
              slots[2].kind == ResolvedActionKind::CopyMenu && !slots[2].is_context_injected() &&
              slots[3].kind == ResolvedActionKind::Standard && slots[3].standard == SelectionActionKind::Shelf,
          "CopyMenu slot immediately follows Copy without triggering divider");

    // Append selection inserts newline only when boundary lacks one and preserves indentation.
    check(append_selection_text(L"", L"first") == L"first", "Append into empty clipboard writes raw selection");
    check(append_selection_text(L"first", L"  second") == L"first\n  second", "Append joins with newline preserving indent");
    check(append_selection_text(L"first\n", L"second") == L"first\nsecond", "Append avoids double newline when prev ends with LF");
    check(append_selection_text(L"first", L"\nsecond") == L"first\nsecond", "Append avoids double newline when addition starts with LF");

    // Multiline detection & single-line unwrap copy matching MSnip v1.5.3 cases.
    check(!selection_has_multiple_lines(L"  single line \n"), "Trailing newline alone is not multiline");
    check(selection_has_multiple_lines(L"line1\nline2"), "LF marks multiline");
    check(selection_has_multiple_lines(L"line1\u2028line2"), "Unicode line separator marks multiline");

    for (const wchar_t* sep : {L"\n", L"\r", L"\r\n", L"\u0085", L"\u2028", L"\u2029"}) {
        const std::wstring sample = std::wstring(L"\u7b2c\u4e00\u53e5\u3002") + sep + L"  " + sep + sep +
                                    L"\u7b2c\u4e8c\u6bb5" + sep + L"\u6587\u672c" + sep + L"\u3002";
        check(single_line_for_copy(sample) == L"\u7b2c\u4e00\u53e5\u3002\u7b2c\u4e8c\u6bb5\u6587\u672c\u3002",
              "Single-line copy collapses blank lines and joins CJK seamlessly");
    }
    check(single_line_for_copy(L"First.\n\nSecond para-\ngraph.\n- List item") == L"First. Second paragraph. - List item",
          "Rejoin hyphenated English word and preserve list item spacing");
    check(single_line_for_copy(L"Key-\n\nvalue") == L"Key- value",
          "Blank line breaks hyphen word-join");
    check(single_line_for_copy(L"1-\nitem") == L"1- item", "Digit before hyphen is not treated as split word");
    check(single_line_for_copy(L"-\nitem") == L"- item", "Bare hyphen stays spaced");
    check(single_line_for_copy(L"C:\\work\\\n\\\nfile.txt") == L"C:\\work\\\\file.txt",
          "Preserve Windows backslashes");
    check(single_line_for_copy(L"end\\\n\\") == L"end\\\\", "Preserve trailing backslash");
    check(single_line_for_copy(L"\u4fdd\u7559\u3002\\\n\\\n\u9a8c\u8bc1\u901a\u8fc7\u3002") == L"\u4fdd\u7559\u3002\u9a8c\u8bc1\u901a\u8fc7\u3002",
          "Collapse Markdown double hard line break");
    check(single_line_for_copy(L"C:\\work\\\nfile.txt") == L"C:\\work\\file.txt", "Keep Windows path backslash intact");
    check(single_line_for_copy(L"A  B\\nC") == L"A  B\\nC", "Keep internal spaces and literal \\n");
    check(single_line_for_copy(L"  \r\n\t ").empty(), "Whitespace-only collapses to empty");
}

void placement_compact_and_terminal_trim() {
    // Max selection length raised to 16,000 characters (matching MSnip v1.5.4).
    check(is_valid_bubble_selection(std::wstring(16000, L'a')), "Accept 16,000-char selection");
    check(!is_valid_bubble_selection(std::wstring(16001, L'a')), "Reject >16,000-char selection");

    // Terminal grid trailing-space trim preserves indentation and line breaks.
    check(trim_terminal_selection_lines(L"  echo hi     \r\n    next line\t  \nlast   ") ==
              L"  echo hi\r\n    next line\nlast",
          "Trim trailing spaces/tabs per line while preserving indent & CRLF/LF");
    check(trim_terminal_selection_lines(L"   \n  foo  ") == L"\n  foo",
          "Whitespace-only terminal line trims to empty without losing newline");

    // Above / Below placement with top/bottom clamping and negative virtual-desktop coordinates.
    const Rect work{0, 0, 1920, 1040};
    const auto above = selection_bubble_bar_frame({500, 300}, work, {160, 32}, 10, 12, 8, SelectionBubblePosition::Above);
    check(above == Rect{420, 258, 580, 290}, "Place bar above cursor by default");
    const auto below = selection_bubble_bar_frame({500, 300}, work, {160, 32}, 10, 12, 8, SelectionBubblePosition::Below);
    check(below == Rect{420, 312, 580, 344}, "Place bar below cursor when Below is configured");
    const auto flipped_from_top = selection_bubble_bar_frame({500, 16}, work, {160, 32}, 10, 12, 8, SelectionBubblePosition::Above);
    check(flipped_from_top.top == 28, "Flip Above bar below cursor near top work-area edge");
    const auto flipped_from_bottom = selection_bubble_bar_frame({500, 1020}, work, {160, 32}, 10, 12, 8, SelectionBubblePosition::Below);
    check(flipped_from_bottom.bottom == 1010, "Flip Below bar above cursor near bottom work-area edge");
    const auto neg = selection_bubble_bar_frame({-1915, -300}, {-1920, -1080, 0, 0}, {160, 32}, 10, 12, 8, SelectionBubblePosition::Above);
    check(neg.left == -1912 && neg.right == -1752, "Clamp bar inside negative-coordinate monitor");

    // Compact icon centered inside full bar & expanded outward around primary center.
    const auto compact = selection_bubble_compact_frame(above, {26, 26});
    check(compact == Rect{487, 261, 513, 287}, "Compact icon centers inside full bar rect");
    const auto expanded = selection_bubble_expanded_frame(compact, {160, 32}, 80, work, 8);
    check(expanded == above, "Expanded bar aligns primary center directly over compact icon");

    // Centered expansion order keeps primary action anchored in middle.
    const std::vector<SelectionResolvedAction> three{
        {ResolvedActionKind::Standard, SelectionActionKind::Translate, {}, 0, {}},
        {ResolvedActionKind::Standard, SelectionActionKind::Search, {}, 0, {}},
        {ResolvedActionKind::Standard, SelectionActionKind::Pin, {}, 0, {}},
    };
    const auto ordered3 = centered_selection_expansion_order(three, false);
    check(ordered3.primary_index == 1 && ordered3.actions[1].standard == SelectionActionKind::Translate &&
              ordered3.actions[2].standard == SelectionActionKind::Search &&
              ordered3.actions[0].standard == SelectionActionKind::Pin,
          "3-action compact expansion keeps primary in center and spreads secondary outward");

    // Even count with Copy as secondary respects expanding_left direction.
    const std::vector<SelectionResolvedAction> two_copy{
        {ResolvedActionKind::Standard, SelectionActionKind::Translate, {}, 0, {}},
        {ResolvedActionKind::Standard, SelectionActionKind::Copy, {}, 0, {}},
    };
    const auto right2 = centered_selection_expansion_order(two_copy, false);
    const auto left2 = centered_selection_expansion_order(two_copy, true);
    check(right2.primary_index == 0 && right2.actions[0].standard == SelectionActionKind::Translate &&
              right2.actions[1].standard == SelectionActionKind::Copy,
          "2-action expansion right keeps Copy on right side");
    check(left2.primary_index == 1 && left2.actions[1].standard == SelectionActionKind::Translate &&
              left2.actions[0].standard == SelectionActionKind::Copy,
          "2-action expansion left puts Copy on left side when near right edge");
}
void selection_inspection_policy() {
    using enum SelectionReading;
    using enum SelectionStep;
    check(SelectionInspection::delays_ms == std::array{40, 120, 245}, "Retries are relative to release");
    SelectionInspection by_default(Unavailable, false, false);
    check(by_default.step(Unavailable, false, false, true) == Retry &&
          by_default.step(Unavailable, false, false, true) == Retry &&
          by_default.step(Unavailable, false, true, true) == Stop, "No default copy fallback");
    SelectionInspection opted(Unavailable, false, true);
    check(opted.step(Unavailable, false, false, true) == Retry &&
          opted.step(Unavailable, false, false, true) == Retry &&
          opted.step(Unavailable, false, true, true) == MenuCopy, "Only the final read may use an opted-in menu");
    SelectionInspection late(Empty, false, true);
    check(late.step(Empty, false, false, true) == Retry && late.step(Text, false, true, true) == Show,
          "A delayed accessibility selection wins, including after an empty range");
    for (auto prior : {Empty, Text, Blocked}) {
        SelectionInspection missing(prior, false, true);
        check(missing.step(Unavailable, false, true, true) == Stop, "Any previous selection answer precludes a menu copy");
    }
    SelectionInspection empty(Unavailable, false, true);
    check(empty.step(Empty, false, false, true) == Retry &&
          empty.step(Unavailable, false, true, true) == Stop, "An explicit empty range permanently vetoes menu copy");
    SelectionInspection guarded(Unavailable, false, true);
    check(guarded.step(Unavailable, false, false, false) == Retry &&
          guarded.step(Unavailable, false, true, true) == Stop, "A changed clipboard or obscured point invalidates the whole gesture");
    SelectionInspection protected_input(Unavailable, false, true);
    check(protected_input.step(Blocked, false, false, true) == Stop, "A password or unverified focus stops immediately");
    SelectionInspection terminal(Unavailable, true, true);
    check(terminal.step(Empty, false, true, true) == Terminal, "Terminals must never dispatch the copy menu");
    SelectionInspection stale(Text, true, true);
    check(stale.step(Text, true, false, true) == Retry &&
          stale.step(Unavailable, false, true, true) == Stop, "A stale selection cannot turn into a clipboard read");
}
} // namespace

int main() {
    try {
        sanitization_and_order();
        urls_and_search();
        paths_colors_and_resolution();
        shelf_copy_and_numeric_selections();
        placement_compact_and_terminal_trim();
        selection_inspection_policy();
        std::puts("Selection action bar core tests passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
