#include "core/selection_action_bar.hpp"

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
} // namespace

int main() {
    try {
        sanitization_and_order();
        urls_and_search();
        paths_colors_and_resolution();
        std::puts("Selection action bar core tests passed");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
