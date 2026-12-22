#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace wsnip {

enum class SelectionActionKind : int {
    OpenLink = 0,
    OpenPath = 1,
    Translate = 2,
    Copy = 3,
    Search = 4,
    Pin = 5,
    Polish = 6,
    Explain = 7,
    Speak = 8,
    Shelf = 9,
    Count = 10,
};

enum class SelectionCopyMode : int {
    Plain = 0,
    Append = 1,
    SingleLine = 2,
};

enum class SelectionSearchEngine : int {
    Bing = 0,
    Google = 1,
    Baidu = 2,
    Count = 3,
};

inline constexpr bool selection_action_is_context_only(SelectionActionKind kind) {
    return kind == SelectionActionKind::OpenLink || kind == SelectionActionKind::OpenPath;
}

std::vector<SelectionActionKind> default_selection_actions();
std::vector<SelectionActionKind> sanitize_selection_actions(std::span<const SelectionActionKind> raw);
std::vector<SelectionActionKind> full_selection_action_order(std::span<const SelectionActionKind> preferred);

std::wstring selection_search_url(SelectionSearchEngine engine, std::wstring_view raw_query);

struct SourceLocationSplit {
    std::wstring path;
    std::wstring location;
};
SourceLocationSplit split_source_location(std::wstring_view path);

struct SelectionSourceLocation {
    int32_t line{};
    int32_t column{1};
    bool operator==(const SelectionSourceLocation&) const = default;
};

std::optional<SelectionSourceLocation> parse_source_location(std::wstring_view suffix);

// Build a safe editor jump URI (e.g. vscode://file/C:/.../foo.cpp:42:10 or
// clion://open?file=C:/...&line=42&column=10) for known Windows editors.
// Returns empty string for unknown editors, directories, or unsafe/UNC paths.
std::wstring editor_jump_url(std::wstring_view local_file_path, const SelectionSourceLocation& location,
                             std::wstring_view editor_process_name);

struct SelectionRelativePath {
    std::wstring path;     // Forward-slash normalized relative path (e.g. L"src/win/app.cpp")
    std::wstring location; // Optional trailing source location (e.g. L":42:10")
    bool operator==(const SelectionRelativePath&) const = default;
};

std::optional<SelectionRelativePath> parse_selection_relative_path(std::wstring_view raw);

struct SelectionPathProbe {
    bool is_directory{};
    bool is_executable{};
    std::wstring resolved_path;
};
using SelectionPathProbeFn = std::function<std::optional<SelectionPathProbe>(std::wstring_view)>;

struct SelectionLocalPath {
    std::wstring path;
    bool is_directory{};
    bool is_image{};
    bool is_executable_or_restricted{};
    std::wstring source_location;
};

std::wstring detect_selection_url(std::wstring_view raw);
std::optional<uint32_t> detect_selection_color(std::wstring_view raw);
std::optional<SelectionLocalPath> detect_selection_local_path(std::wstring_view raw, std::wstring_view home_directory,
                                                              const SelectionPathProbeFn& probe);
std::optional<SelectionLocalPath> resolve_selection_relative_path(const SelectionRelativePath& relative,
                                                                  std::span<const std::wstring> candidate_roots,
                                                                  const SelectionPathProbeFn& probe);

enum class ResolvedActionKind {
    OpenUrl,
    OpenFile,
    OpenDirectory,
    RevealInExplorer,
    PinImageFile,
    PinColor,
    Standard,
    CopyMenu,
};

struct SelectionResolvedAction {
    ResolvedActionKind kind{ResolvedActionKind::Standard};
    SelectionActionKind standard{SelectionActionKind::Translate};
    std::wstring payload;
    uint32_t color{};
    std::wstring source_location;

    bool is_context_injected() const {
        return kind != ResolvedActionKind::Standard && kind != ResolvedActionKind::CopyMenu;
    }
    bool operator==(const SelectionResolvedAction&) const = default;
};

std::vector<SelectionResolvedAction> resolve_selection_actions(std::wstring_view raw_text,
                                                               std::span<const SelectionActionKind> configured,
                                                               const std::optional<SelectionLocalPath>& local_path = std::nullopt);
std::vector<SelectionResolvedAction> expand_selection_bar_slots(std::span<const SelectionResolvedAction> actions);

bool is_valid_bubble_selection(std::wstring_view raw);
bool selection_has_multiple_lines(std::wstring_view raw);
std::wstring append_selection_text(std::wstring_view previous, std::wstring_view addition);
std::wstring single_line_for_copy(std::wstring_view raw);

} // namespace wsnip
