#include "core/selection_action_bar.hpp"

#include "core/color_text.hpp"

#include <algorithm>
#include <array>

namespace wsnip {
namespace {
constexpr auto ws_chars = L" \t\r\n\v\f";

constexpr wchar_t lower_ascii(wchar_t ch) {
    return ch >= L'A' && ch <= L'Z' ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch;
}

std::wstring lowercase(std::wstring_view text) {
    std::wstring out(text);
    for (auto& ch : out) ch = lower_ascii(ch);
    return out;
}

std::wstring_view trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(ws_chars);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(ws_chars) - first + 1);
}

bool is_matching_pair(wchar_t l, wchar_t r) {
    switch (l) {
    case L'<': return r == L'>';
    case L'(': return r == L')';
    case L'[': return r == L']';
    case L'"': return r == L'"';
    case L'\'': return r == L'\'';
    case L'`': return r == L'`';
    case 0x300c: return r == 0x300d; // 「 」
    case 0x300e: return r == 0x300f; // 『 』
    case 0x201c: return r == 0x201d; // “ ”
    case 0x2018: return r == 0x2019; // ‘ ’
    case 0xff08: return r == 0xff09; // （ ）
    default: return false;
    }
}

std::wstring strip_wrappers(std::wstring_view raw, std::wstring_view trailing) {
    auto s = trim(raw);
    for (int pass = 0; pass < 2; ++pass) {
        while (!s.empty() && trailing.find(s.back()) != trailing.npos) s.remove_suffix(1);
        if (s.size() >= 3 && is_matching_pair(s.front(), s.back())) {
            s.remove_prefix(1);
            s.remove_suffix(1);
        }
    }
    return std::wstring(trim(s));
}

bool is_ascii_alnum(wchar_t ch) {
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
}

bool is_ascii_digit(wchar_t ch) { return ch >= L'0' && ch <= L'9'; }

bool has_pipe_token(std::wstring_view table, std::wstring_view token) {
    if (token.empty() || token.find(L'|') != token.npos) return false;
    std::wstring needle;
    needle.reserve(token.size() + 2);
    needle.push_back(L'|');
    needle.append(token);
    needle.push_back(L'|');
    return table.find(needle) != table.npos;
}

constexpr std::wstring_view image_extensions = L"|png|jpg|jpeg|webp|gif|heic|heif|avif|bmp|tif|tiff|";
constexpr std::wstring_view restricted_extensions =
    L"|exe|msi|msp|bat|cmd|ps1|psm1|psd1|vbs|vbe|js|jse|wsf|wsh|scr|com|pif|lnk|url|reg|msc|hta|cpl|jar|py|sh|appref-ms|";
constexpr std::wstring_view common_tlds =
    L"|com|cn|org|net|io|dev|app|ai|online|me|co|edu|gov|top|xyz|site|tech|cc|uk|jp|de|fr|hk|tw|kr|sg|";
constexpr std::wstring_view bare_relative_extensions =
    L"|swift|m|mm|h|hh|hxx|c|cc|cpp|cxx|hpp|cs|rs|go|py|rb|js|jsx|ts|tsx|vue|svelte|java|kt|php|sh|zsh|bash|ps1|css|scss|html|xml|xaml|json|jsonc|yaml|yml|toml|ini|conf|plist|strings|sql|md|mdx|txt|log|csv|pdf|docx|xlsx|pptx|png|jpg|jpeg|gif|webp|heic|svg|ico|mp4|mov|zip|cmake|rc|";
constexpr std::wstring_view special_relative_names =
    L"|Makefile|Dockerfile|CMakeLists.txt|.gitignore|.gitmodules|.editorconfig|.env|";
constexpr std::wstring_view jetbrains_schemes =
    L"|idea|pycharm|webstorm|phpstorm|rubymine|clion|goland|datagrip|rider|rustrover|";

std::wstring path_extension_lower(std::wstring_view path) {
    const auto slash = path.find_last_of(L"\\/");
    const auto filename = slash == path.npos ? path : path.substr(slash + 1);
    const auto dot = filename.rfind(L'.');
    if (dot == filename.npos || dot + 1 >= filename.size()) return {};
    return lowercase(filename.substr(dot + 1));
}

bool valid_url_host(std::wstring_view host) {
    if (host.empty() || host.front() == L'.' || host.back() == L'.' || host.front() == L'-' || host.back() == L'-')
        return false;
    bool has_dot = false;
    for (size_t i = 0; i < host.size(); ++i) {
        const wchar_t ch = host[i];
        if (ch == L'.') {
            if (i > 0 && host[i - 1] == L'.') return false;
            has_dot = true;
        } else if (!is_ascii_alnum(ch) && ch != L'-') {
            return false;
        }
    }
    return has_dot;
}

bool is_blocked_windows_path(std::wstring_view path) {
    if (path.size() >= 2 && (path[0] == L'\\' || path[0] == L'/') && (path[1] == L'\\' || path[1] == L'/'))
        return true; // UNC share (\\server\...) or device namespace (\\?\..., \\.\...)
    return false;
}

bool has_drive_prefix(std::wstring_view path) {
    return path.size() >= 3 &&
           ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) &&
           path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

int hex_value(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
    if (ch >= L'A' && ch <= L'F') return ch - L'A' + 10;
    return -1;
}

std::wstring decode_file_url_path(std::wstring_view token) {
    // Support file:///C:/... and file://localhost/C:/...
    const auto lower = lowercase(token);
    size_t offset = 0;
    if (lower.starts_with(L"file:///")) offset = 8;
    else if (lower.starts_with(L"file://localhost/")) offset = 17;
    else return {};
    const auto raw = token.substr(offset);
    if (raw.find(L"%00") != raw.npos) return {};
    std::string bytes;
    bytes.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'%' && i + 2 < raw.size()) {
            const int hi = hex_value(raw[i + 1]);
            const int lo = hex_value(raw[i + 2]);
            if (hi >= 0 && lo >= 0) {
                bytes.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        const auto cp = static_cast<uint32_t>(raw[i]);
        if (cp < 0x80) bytes.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
            bytes.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            bytes.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else {
            bytes.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            bytes.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            bytes.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }
    // Decode UTF-8 back into wstring (BMP / UTF-16 safe).
    std::wstring out;
    out.reserve(bytes.size());
    for (size_t i = 0; i < bytes.size();) {
        const auto b0 = static_cast<unsigned char>(bytes[i]);
        if (b0 < 0x80) {
            out.push_back(b0 == '/' ? L'\\' : static_cast<wchar_t>(b0));
            ++i;
        } else if ((b0 & 0xe0) == 0xc0 && i + 1 < bytes.size()) {
            const uint32_t cp = ((b0 & 0x1fu) << 6) | (static_cast<unsigned char>(bytes[i + 1]) & 0x3fu);
            out.push_back(static_cast<wchar_t>(cp));
            i += 2;
        } else if ((b0 & 0xf0) == 0xe0 && i + 2 < bytes.size()) {
            const uint32_t cp = ((b0 & 0x0fu) << 12) | ((static_cast<unsigned char>(bytes[i + 1]) & 0x3fu) << 6) |
                                (static_cast<unsigned char>(bytes[i + 2]) & 0x3fu);
            out.push_back(static_cast<wchar_t>(cp));
            i += 3;
        } else {
            return {};
        }
    }
    return has_drive_prefix(out) ? out : std::wstring{};
}

void append_utf8_percent_encoded(std::wstring& out, std::wstring_view text) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    const auto emit_byte = [&](unsigned char byte) {
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
            byte == '-' || byte == '_' || byte == '.' || byte == '~') {
            out.push_back(static_cast<wchar_t>(byte));
        } else {
            out.push_back(L'%');
            out.push_back(hex[byte >> 4]);
            out.push_back(hex[byte & 0xf]);
        }
    };
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < text.size()) {
                const uint32_t lo = static_cast<uint32_t>(text[i + 1]);
                if (lo >= 0xdc00 && lo <= 0xdfff) {
                    cp = 0x10000 + (((cp - 0xd800) << 10) | (lo - 0xdc00));
                    ++i;
                }
            }
        }
        if (cp < 0x80) {
            emit_byte(static_cast<unsigned char>(cp));
        } else if (cp < 0x800) {
            emit_byte(static_cast<unsigned char>(0xc0 | (cp >> 6)));
            emit_byte(static_cast<unsigned char>(0x80 | (cp & 0x3f)));
        } else if (cp < 0x10000) {
            emit_byte(static_cast<unsigned char>(0xe0 | (cp >> 12)));
            emit_byte(static_cast<unsigned char>(0x80 | ((cp >> 6) & 0x3f)));
            emit_byte(static_cast<unsigned char>(0x80 | (cp & 0x3f)));
        } else {
            emit_byte(static_cast<unsigned char>(0xf0 | (cp >> 18)));
            emit_byte(static_cast<unsigned char>(0x80 | ((cp >> 12) & 0x3f)));
            emit_byte(static_cast<unsigned char>(0x80 | ((cp >> 6) & 0x3f)));
            emit_byte(static_cast<unsigned char>(0x80 | (cp & 0x3f)));
        }
    }
}
std::wstring unescape_shell_spaces(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\\' && i + 1 < text.size() && text[i + 1] == L' ') {
            out.push_back(L' ');
            ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::wstring extract_embedded_path_token(std::wstring_view raw) {
    const auto is_stop = [](wchar_t ch) {
        return ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == L'"' || ch == L'\'' ||
               ch == L'`' || ch == L'<' || ch == L'>' || ch == L'|' || ch == L'(' || ch == L')' ||
               ch == L'[' || ch == L']' || ch == L'{' || ch == L'}' || ch == L',' || ch == L';';
    };
    const auto scan_token = [&](size_t start) {
        size_t end = start;
        while (end < raw.size() && !is_stop(raw[end])) {
            if (raw[end] == L' ') {
                if (end > start && raw[end - 1] == L'\\') { ++end; continue; }
                break;
            }
            ++end;
        }
        return std::wstring(raw.substr(start, end - start));
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        const bool boundary = (i == 0 || raw[i - 1] == L' ' || raw[i - 1] == L'\t' || is_stop(raw[i - 1]));
        if (!boundary) continue;
        const auto rest = raw.substr(i);
        if (rest.size() >= 8) {
            const auto low = lowercase(rest.substr(0, 7));
            if (low == L"file://") return scan_token(i);
        }
        if (rest.size() >= 3 && (rest.starts_with(L"~/") || rest.starts_with(L"~\\"))) {
            return scan_token(i);
        }
        if (has_drive_prefix(rest)) {
            return scan_token(i);
        }
    }
    return {};
}
} // namespace

std::vector<SelectionActionKind> default_selection_actions() {
    return {
        SelectionActionKind::OpenLink,
        SelectionActionKind::OpenPath,
        SelectionActionKind::Translate,
        SelectionActionKind::Search,
        SelectionActionKind::Pin,
    };
}

std::vector<SelectionActionKind> sanitize_selection_actions(std::span<const SelectionActionKind> raw) {
    std::vector<SelectionActionKind> out;
    out.reserve(static_cast<size_t>(SelectionActionKind::Count));
    for (const auto kind : raw) {
        const int v = static_cast<int>(kind);
        if (v < 0 || v >= static_cast<int>(SelectionActionKind::Count)) continue;
        if (std::ranges::find(out, kind) == out.end()) out.push_back(kind);
    }
    if (out.empty()) out.push_back(SelectionActionKind::Translate);
    return out;
}

std::vector<SelectionActionKind> full_selection_action_order(std::span<const SelectionActionKind> preferred) {
    std::vector<SelectionActionKind> out;
    out.reserve(static_cast<size_t>(SelectionActionKind::Count));
    for (const auto kind : preferred) {
        const int v = static_cast<int>(kind);
        if (v >= 0 && v < static_cast<int>(SelectionActionKind::Count) && std::ranges::find(out, kind) == out.end())
            out.push_back(kind);
    }
    for (int i = 0; i < static_cast<int>(SelectionActionKind::Count); ++i) {
        const auto kind = static_cast<SelectionActionKind>(i);
        if (std::ranges::find(out, kind) == out.end()) out.push_back(kind);
    }
    return out;
}

std::wstring selection_search_url(SelectionSearchEngine engine, std::wstring_view raw_query) {
    std::wstring collapsed;
    collapsed.reserve(std::min<size_t>(raw_query.size(), 300));
    bool in_space = true;
    for (const wchar_t ch : raw_query) {
        if (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n') {
            if (!in_space && collapsed.size() < 300) {
                collapsed.push_back(L' ');
                in_space = true;
            }
        } else {
            if (collapsed.size() >= 300) break;
            collapsed.push_back(ch);
            in_space = false;
        }
    }
    while (!collapsed.empty() && collapsed.back() == L' ') collapsed.pop_back();
    if (collapsed.empty()) return {};
    std::wstring url;
    switch (engine) {
    case SelectionSearchEngine::Google: url = L"https://www.google.com/search?q="; break;
    case SelectionSearchEngine::Baidu:  url = L"https://www.baidu.com/s?wd="; break;
    case SelectionSearchEngine::Bing:
    default:                            url = L"https://www.bing.com/search?q="; break;
    }
    append_utf8_percent_encoded(url, collapsed);
    return url;
}

SourceLocationSplit split_source_location(std::wstring_view path) {
    // Match #L12, #L12-L34, :12, :12:34, :12-34 at end of path.
    if (path.empty()) return {};
    const auto hash = path.rfind(L'#');
    if (hash != path.npos && hash + 2 < path.size() && lower_ascii(path[hash + 1]) == L'l') {
        size_t i = hash + 2;
        const size_t first_start = i;
        while (i < path.size() && is_ascii_digit(path[i])) ++i;
        if (i > first_start) {
            if (i == path.size()) return {std::wstring(path.substr(0, hash)), std::wstring(path.substr(hash))};
            if (path[i] == L'-') {
                ++i;
                if (i < path.size() && lower_ascii(path[i]) == L'l') ++i;
                const size_t second_start = i;
                while (i < path.size() && is_ascii_digit(path[i])) ++i;
                if (i > second_start && i == path.size())
                    return {std::wstring(path.substr(0, hash)), std::wstring(path.substr(hash))};
            }
        }
    }
    // Check trailing :digits([:-]digits)? without stripping Windows drive colon at index 1.
    size_t i = path.size();
    while (i > 0 && is_ascii_digit(path[i - 1])) --i;
    if (i < path.size() && i > 2) {
        size_t sep = i - 1;
        if (path[sep] == L':') {
            // Could be :line or :line:col
            size_t prev_end = sep;
            size_t prev_start = prev_end;
            while (prev_start > 0 && is_ascii_digit(path[prev_start - 1])) --prev_start;
            if (prev_start < prev_end && prev_start > 2 && path[prev_start - 1] == L':') {
                return {std::wstring(path.substr(0, prev_start - 1)), std::wstring(path.substr(prev_start - 1))};
            }
            return {std::wstring(path.substr(0, sep)), std::wstring(path.substr(sep))};
        }
        if (path[sep] == L'-') {
            size_t prev_end = sep;
            size_t prev_start = prev_end;
            while (prev_start > 0 && is_ascii_digit(path[prev_start - 1])) --prev_start;
            if (prev_start < prev_end && prev_start > 2 && path[prev_start - 1] == L':') {
                return {std::wstring(path.substr(0, prev_start - 1)), std::wstring(path.substr(prev_start - 1))};
            }
        }
    }
    // Match (line) or (line, col) at end of path (MSVC/C# compiler output format).
    if (path.size() >= 4 && path.back() == L')') {
        const auto open = path.rfind(L'(');
        if (open != path.npos && open > 2) {
            const auto inner = path.substr(open + 1, path.size() - open - 2);
            bool ok = !inner.empty();
            bool saw_digit = false;
            int commas = 0;
            for (const wchar_t ch : inner) {
                if (is_ascii_digit(ch)) saw_digit = true;
                else if (ch == L',') { ++commas; }
                else if (ch == L' ') {}
                else { ok = false; break; }
            }
            if (ok && saw_digit && commas <= 1) {
                return {std::wstring(path.substr(0, open)), std::wstring(path.substr(open))};
            }
        }
    }
    return {std::wstring(path), {}};
}

std::optional<SelectionSourceLocation> parse_source_location(std::wstring_view suffix) {
    if (suffix.empty()) return std::nullopt;
    std::vector<int64_t> numbers;
    size_t i = 0;
    while (i < suffix.size()) {
        if (!is_ascii_digit(suffix[i])) {
            ++i;
            continue;
        }
        int64_t value = 0;
        while (i < suffix.size() && is_ascii_digit(suffix[i])) {
            value = value * 10 + (suffix[i] - L'0');
            if (value > INT32_MAX) return std::nullopt;
            ++i;
        }
        numbers.push_back(value);
        if (numbers.size() > 2) break;
    }
    if (numbers.empty() || numbers[0] <= 0) return std::nullopt;
    const int32_t line = static_cast<int32_t>(numbers[0]);
    int32_t column = 1;
    if (numbers.size() == 2) {
        if (numbers[1] <= 0) return std::nullopt;
        const int32_t second = static_cast<int32_t>(numbers[1]);
        if (suffix.find(L'-') == suffix.npos) {
            column = second;
        } else if (second < line) {
            return std::nullopt;
        }
    }
    return SelectionSourceLocation{line, column};
}

std::wstring editor_jump_url(std::wstring_view local_file_path, const SelectionSourceLocation& location,
                             std::wstring_view editor_process_name) {
    if (location.line <= 0 || location.column <= 0) return {};
    if (local_file_path.size() <= 3 || !has_drive_prefix(local_file_path) || is_blocked_windows_path(local_file_path) ||
        local_file_path.find(L'\0') != local_file_path.npos ||
        local_file_path.back() == L'\\' || local_file_path.back() == L'/') {
        return {};
    }
    // Strip path/extension from process name.
    const auto slash = editor_process_name.find_last_of(L"\\/");
    auto proc = lowercase(slash == editor_process_name.npos ? editor_process_name : editor_process_name.substr(slash + 1));
    if (proc.ends_with(L".exe")) proc.resize(proc.size() - 4);
    if (proc.ends_with(L"64")) proc.resize(proc.size() - 2);

    std::wstring scheme;
    bool jetbrains = false;
    if (proc == L"code") scheme = L"vscode";
    else if (proc == L"code - insiders" || proc == L"code-insiders") scheme = L"vscode-insiders";
    else if (proc == L"cursor") scheme = L"cursor";
    else if (proc == L"windsurf") scheme = L"windsurf";
    else if (proc == L"vscodium" || proc == L"codium") scheme = L"vscodium";
    else if (has_pipe_token(jetbrains_schemes, proc)) {
        scheme = proc;
        jetbrains = true;
    } else {
        return {};
    }

    // Normalize backslashes to forward slashes and encode path cleanly (preserving ':' on drive letter and '/').
    std::wstring normalized(local_file_path);
    for (auto& ch : normalized) if (ch == L'\\') ch = L'/';
    std::wstring encoded;
    encoded.reserve(normalized.size() + 32);
    for (size_t idx = 0; idx < normalized.size(); ++idx) {
        const wchar_t ch = normalized[idx];
        if (ch == L'/' || (idx == 1 && ch == L':')) {
            encoded.push_back(ch);
        } else {
            append_utf8_percent_encoded(encoded, std::wstring_view(&ch, 1));
        }
    }

    if (jetbrains) {
        return scheme + L"://open?file=" + encoded +
               L"&line=" + std::to_wstring(location.line) +
               L"&column=" + std::to_wstring(location.column);
    }
    // VS Code family expects scheme://file/C:/path:line:col
    return scheme + L"://file/" + encoded +
           L":" + std::to_wstring(location.line) +
           L":" + std::to_wstring(location.column);
}

std::optional<SelectionRelativePath> parse_selection_relative_path(std::wstring_view raw) {
    if (raw.empty() || raw.size() > 1024 ||
        raw.find_first_of(L"\r\n") != raw.npos ||
        raw.find(L'\0') != raw.npos) {
        return std::nullopt;
    }
    const auto trimmed = trim(raw);
    auto token = strip_wrappers(trimmed, L",;!?，；！？。");
    if (!token.empty() && token.back() == L'.' && !token.ends_with(L"..")) token.pop_back();
    if (token.empty() || token.starts_with(L"/") || token.starts_with(L"\\") ||
        token.starts_with(L"~") || has_drive_prefix(token) ||
        token.find(L"//") != token.npos || token.find(L"\\\\") != token.npos ||
        !detect_selection_url(token).empty()) {
        return std::nullopt;
    }

    // Normalize path separators to forward slash before splitting source location.
    std::wstring normalized = unescape_shell_spaces(token);
    for (auto& ch : normalized) if (ch == L'\\') ch = L'/';
    const auto split = split_source_location(normalized);
    if (split.path.empty()) return std::nullopt;

    // Validate characters: disallow control characters and shell/Windows forbidden characters.
    for (const wchar_t ch : split.path) {
        if (ch < 0x20 || ch == 0x7f ||
            ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'|' || ch == L'?' || ch == L'*') {
            return std::nullopt;
        }
    }

    const bool directory = split.path.back() == L'/';
    std::wstring_view body = directory ? std::wstring_view(split.path).substr(0, split.path.size() - 1) : std::wstring_view(split.path);
    if (body.empty()) return std::nullopt;

    std::vector<std::wstring_view> parts;
    size_t pos = 0;
    while (pos <= body.size()) {
        const size_t next = body.find(L'/', pos);
        const auto part = next == body.npos ? body.substr(pos) : body.substr(pos, next - pos);
        if (part.empty()) return std::nullopt;
        parts.push_back(part);
        if (next == body.npos) break;
        pos = next + 1;
    }
    if (parts.empty()) return std::nullopt;
    const auto first = parts.front();
    const auto last = parts.back();
    if (last.back() == L'.' && last != L"." && last != L"..") return std::nullopt;

    const bool explicit_rel = (first == L"." || first == L"..");
    bool has_letter = false;
    for (const wchar_t ch : split.path) {
        if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || ch >= 0x80) {
            has_letter = true;
            break;
        }
    }
    if (!explicit_rel && !has_letter) return std::nullopt;

    bool leading_parents = (first == L"..");
    for (size_t idx = (first == L"." ? 1 : 0); idx < parts.size(); ++idx) {
        const auto part = parts[idx];
        if (part == L".." && leading_parents) continue;
        leading_parents = false;
        if (part == L"." || part == L".." || part.size() > 255 ||
            part.front() == L' ' || part.back() == L' ') {
            return std::nullopt;
        }
    }
    // Reject unquoted prose starting with space in first component (e.g., "hello world/foo.txt").
    if (first.find(L' ') != first.npos && trimmed.starts_with(token)) return std::nullopt;

    const auto ext = path_extension_lower(last);
    const bool special = has_pipe_token(special_relative_names, last);
    if (!explicit_rel && !directory && !special) {
        if (ext.empty()) return std::nullopt;
        if (parts.size() == 1 && !has_pipe_token(bare_relative_extensions, ext)) return std::nullopt;
    }

    return SelectionRelativePath{split.path, split.location};
}

std::optional<SelectionLocalPath> resolve_selection_relative_path(const SelectionRelativePath& relative,
                                                                  std::span<const std::wstring> candidate_roots,
                                                                  const SelectionPathProbeFn& probe) {
    if (!probe || relative.path.empty()) return std::nullopt;
    const bool want_dir = relative.path.back() == L'/';
    for (const auto& raw_root : candidate_roots) {
        if (raw_root.size() < 3 || !has_drive_prefix(raw_root) || is_blocked_windows_path(raw_root)) continue;
        std::wstring base = raw_root;
        for (auto& ch : base) if (ch == L'/') ch = L'\\';
        while (base.size() > 3 && base.back() == L'\\') base.pop_back();

        // Split base into drive + segments so we can normalize `..` safely without escaping root.
        const std::wstring drive = base.substr(0, 2);
        std::vector<std::wstring> segs;
        size_t pos = 3;
        while (pos < base.size()) {
            const size_t next = base.find(L'\\', pos);
            const auto seg = next == base.npos ? base.substr(pos) : base.substr(pos, next - pos);
            if (!seg.empty()) segs.push_back(seg);
            if (next == base.npos) break;
            pos = next + 1;
        }
        const size_t min_depth = relative.path.starts_with(L"../") ? 0 : segs.size();

        bool escaped = false;
        size_t rpos = 0;
        const std::wstring_view rel_body = want_dir
            ? std::wstring_view(relative.path).substr(0, relative.path.size() - 1)
            : std::wstring_view(relative.path);
        while (rpos <= rel_body.size()) {
            const size_t next = rel_body.find(L'/', rpos);
            const auto part = next == rel_body.npos ? rel_body.substr(rpos) : rel_body.substr(rpos, next - rpos);
            if (part == L"..") {
                if (segs.empty()) { escaped = true; break; }
                segs.pop_back();
            } else if (!part.empty() && part != L".") {
                segs.emplace_back(part);
            }
            if (next == rel_body.npos) break;
            rpos = next + 1;
        }
        if (escaped || segs.size() < min_depth) continue;

        std::wstring candidate = drive;
        for (const auto& seg : segs) {
            candidate.push_back(L'\\');
            candidate.append(seg);
        }
        if (candidate.size() <= 3 || is_blocked_windows_path(candidate)) continue;
        const auto hit = probe(candidate);
        if (!hit) continue;
        if (want_dir && !hit->is_directory) continue;
        const auto& effective = hit->resolved_path.empty() ? candidate : hit->resolved_path;
        if (is_blocked_windows_path(effective)) continue;

        const auto ext1 = path_extension_lower(candidate);
        const auto ext2 = path_extension_lower(effective);
        const bool restricted = hit->is_executable ||
                                has_pipe_token(restricted_extensions, ext1) ||
                                has_pipe_token(restricted_extensions, ext2);
        const bool image = !hit->is_directory && !restricted && has_pipe_token(image_extensions, ext2);
        return SelectionLocalPath{
            effective,
            hit->is_directory,
            image,
            restricted,
            (hit->is_directory || restricted || image) ? std::wstring{} : relative.location,
        };
    }
    return std::nullopt;
}

std::wstring detect_selection_url(std::wstring_view raw) {
    const auto s = strip_wrappers(raw, L".,;:!?。，；：！？");
    if (s.empty() || s.size() > 2048 || s.find_first_of(L" \t\r\n") != s.npos) return {};
    const auto low = lowercase(s);
    if (low.starts_with(L"https://") || low.starts_with(L"http://")) {
        const size_t scheme_end = low.starts_with(L"https://") ? 8 : 7;
        const size_t authority_end = s.find_first_of(L"/?#", scheme_end);
        const auto authority = s.substr(scheme_end, authority_end == s.npos ? s.npos : authority_end - scheme_end);
        if (authority.empty() || authority.find(L'@') != authority.npos) return {};
        const auto colon = authority.rfind(L':');
        const auto host = colon == authority.npos ? authority : authority.substr(0, colon);
        if (!valid_url_host(host) && lowercase(host) != L"localhost") return {};
        return s;
    }
    if (s.find_first_of(L"\\()@") != s.npos) return {};
    const size_t authority_end = s.find_first_of(L"/?#");
    const auto authority = s.substr(0, authority_end);
    const auto colon = authority.rfind(L':');
    const auto host = lowercase(colon == authority.npos ? authority : authority.substr(0, colon));
    if (!valid_url_host(host)) return {};
    if (host.starts_with(L"www.")) {
        const auto dots = std::ranges::count(host, L'.');
        return dots >= 2 ? L"https://" + s : std::wstring{};
    }
    const auto last_dot = host.rfind(L'.');
    if (last_dot == host.npos || !has_pipe_token(common_tlds, host.substr(last_dot + 1))) return {};
    return L"https://" + s;
}

std::optional<uint32_t> detect_selection_color(std::wstring_view raw) {
    const auto s = trim(raw);
    if (s.size() < 4 || s.size() > 32) return std::nullopt;
    const auto low = lowercase(s.substr(0, std::min<size_t>(4, s.size())));
    if (s.front() != L'#' && low != L"rgb(") return std::nullopt;
    return parse_clipboard_color(s);
}

std::optional<SelectionLocalPath> detect_selection_local_path(std::wstring_view raw, std::wstring_view home_directory,
                                                              const SelectionPathProbeFn& probe) {
    if (!probe) return std::nullopt;
    const auto trimmed = trim(raw);
    if (trimmed.empty() || trimmed.size() > 1024 ||
        trimmed.find_first_of(L"\r\n") != trimmed.npos ||
        trimmed.find(L'\0') != trimmed.npos ||
        !detect_selection_url(trimmed).empty()) {
        return std::nullopt;
    }
    const auto try_raw_candidate = [&](std::wstring_view raw_token) -> std::optional<SelectionLocalPath> {
        const auto s = strip_wrappers(raw_token, L",;!?，；！？。");
        if (s.empty() || is_blocked_windows_path(s)) return std::nullopt;
        std::wstring candidate;
        const auto low = lowercase(s);
        const bool is_file_url = low.starts_with(L"file://");
        if (is_file_url) {
            const auto split = split_source_location(s);
            const auto decoded = decode_file_url_path(split.location.starts_with(L'#') ? std::wstring_view(split.path) : std::wstring_view(s));
            if (decoded.empty()) return std::nullopt;
            candidate = decoded;
        } else if (s.starts_with(L"~/") || s.starts_with(L"~\\")) {
            if (home_directory.empty()) return std::nullopt;
            candidate = std::wstring(home_directory);
            while (!candidate.empty() && (candidate.back() == L'\\' || candidate.back() == L'/')) candidate.pop_back();
            candidate.push_back(L'\\');
            candidate.append(s.substr(2));
        } else if (has_drive_prefix(s)) {
            candidate = s;
        } else {
            return std::nullopt;
        }

        const auto probe_variants = [&](std::wstring path_text) -> std::optional<SelectionLocalPath> {
            for (auto& ch : path_text) if (ch == L'/') ch = L'\\';
            const auto try_probe = [&](std::wstring_view path, std::wstring_view location) -> std::optional<SelectionLocalPath> {
                if (path.size() <= 3 || is_blocked_windows_path(path)) return std::nullopt;
                const auto hit = probe(path);
                if (!hit) return std::nullopt;
                const auto& effective = hit->resolved_path.empty() ? std::wstring(path) : hit->resolved_path;
                if (is_blocked_windows_path(effective)) return std::nullopt;
                const auto ext1 = path_extension_lower(path);
                const auto ext2 = path_extension_lower(effective);
                const bool restricted = hit->is_executable ||
                                        has_pipe_token(restricted_extensions, ext1) ||
                                        has_pipe_token(restricted_extensions, ext2);
                const bool image = !hit->is_directory && !restricted && has_pipe_token(image_extensions, ext2);
                return SelectionLocalPath{
                    effective,
                    hit->is_directory,
                    image,
                    restricted,
                    (hit->is_directory || restricted || image) ? std::wstring{} : std::wstring(location),
                };
            };

            const auto split = split_source_location(path_text);
            if (auto hit = try_probe(path_text, {})) return hit;
            if (!split.location.empty()) {
                if (auto hit = try_probe(split.path, split.location)) return hit;
            }
            auto stripped = path_text;
            while (!stripped.empty() && (stripped.back() == L'.' || stripped.back() == L':')) stripped.pop_back();
            if (stripped != path_text) {
                const auto s2 = split_source_location(stripped);
                if (auto hit = try_probe(stripped, {})) return hit;
                if (!s2.location.empty()) {
                    if (auto hit = try_probe(s2.path, s2.location)) return hit;
                }
            }
            return std::nullopt;
        };

        if (auto hit = probe_variants(candidate)) return hit;
        const auto unescaped = unescape_shell_spaces(candidate);
        if (unescaped != candidate) {
            if (auto hit = probe_variants(unescaped)) return hit;
        }
        return std::nullopt;
    };

    if (auto direct = try_raw_candidate(trimmed)) return direct;
    // Fallback: extract an embedded local path token from surrounding prose or compiler/log text.
    const auto embedded = extract_embedded_path_token(trimmed);
    if (!embedded.empty() && embedded != trimmed) {
        if (auto hit = try_raw_candidate(embedded)) return hit;
    }
    return std::nullopt;
}

std::vector<SelectionResolvedAction> resolve_selection_actions(std::wstring_view raw_text,
                                                               std::span<const SelectionActionKind> configured,
                                                               const std::optional<SelectionLocalPath>& local_path) {
    const auto base = sanitize_selection_actions(configured);
    const auto url = detect_selection_url(raw_text);
    const auto effective_path = url.empty() ? local_path : std::nullopt;
    const auto color = (!effective_path && url.empty()) ? detect_selection_color(raw_text) : std::nullopt;

    std::vector<SelectionResolvedAction> leading;
    std::vector<SelectionResolvedAction> regular;
    for (const auto kind : base) {
        switch (kind) {
        case SelectionActionKind::OpenLink:
            if (!url.empty()) leading.push_back({ResolvedActionKind::OpenUrl, kind, url, 0, {}});
            break;
        case SelectionActionKind::OpenPath:
            if (effective_path) {
                if (effective_path->is_executable_or_restricted) {
                    leading.push_back({ResolvedActionKind::RevealInExplorer, kind, effective_path->path, 0, {}});
                } else if (effective_path->is_directory) {
                    leading.push_back({ResolvedActionKind::OpenDirectory, kind, effective_path->path, 0, {}});
                } else {
                    leading.push_back({ResolvedActionKind::OpenFile, kind, effective_path->path, 0, effective_path->source_location});
                    leading.push_back({ResolvedActionKind::RevealInExplorer, kind, effective_path->path, 0, {}});
                }
            }
            break;
        case SelectionActionKind::Pin:
            if (effective_path && effective_path->is_image) {
                leading.push_back({ResolvedActionKind::PinImageFile, kind, effective_path->path, 0, {}});
            } else if (color) {
                leading.push_back({ResolvedActionKind::PinColor, kind, {}, *color, {}});
            } else {
                regular.push_back({ResolvedActionKind::Standard, kind, {}, 0, {}});
            }
            break;
        default:
            regular.push_back({ResolvedActionKind::Standard, kind, {}, 0, {}});
            break;
        }
    }
    leading.insert(leading.end(), std::make_move_iterator(regular.begin()), std::make_move_iterator(regular.end()));
    return leading;
}

std::vector<SelectionResolvedAction> expand_selection_bar_slots(std::span<const SelectionResolvedAction> actions) {
    std::vector<SelectionResolvedAction> out(actions.begin(), actions.end());
    if (out.empty()) {
        out.push_back({ResolvedActionKind::Standard, SelectionActionKind::Translate, {}, 0, {}});
        return out;
    }
    const auto it = std::ranges::find_if(out, [](const SelectionResolvedAction& action) {
        return action.kind == ResolvedActionKind::Standard && action.standard == SelectionActionKind::Copy;
    });
    if (it != out.end()) {
        out.insert(it + 1, {ResolvedActionKind::CopyMenu, SelectionActionKind::Copy, {}, 0, {}});
    }
    return out;
}

namespace {

bool is_line_break_char(wchar_t ch) {
    return ch == L'\n' || ch == L'\r' || ch == 0x0085 || ch == 0x2028 || ch == 0x2029;
}

bool is_horizontal_space(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\v' || ch == L'\f' || ch == 0x00a0 || ch == 0x3000 ||
           (ch >= 0x2000 && ch <= 0x200a);
}

bool is_any_whitespace(wchar_t ch) {
    return is_horizontal_space(ch) || is_line_break_char(ch);
}

std::wstring_view trim_unicode_ws(std::wstring_view text) {
    size_t start = 0;
    while (start < text.size() && is_any_whitespace(text[start])) ++start;
    size_t end = text.size();
    while (end > start && is_any_whitespace(text[end - 1])) --end;
    return text.substr(start, end - start);
}

std::wstring_view trim_horizontal_ws(std::wstring_view text) {
    size_t start = 0;
    while (start < text.size() && is_horizontal_space(text[start])) ++start;
    size_t end = text.size();
    while (end > start && is_horizontal_space(text[end - 1])) --end;
    return text.substr(start, end - start);
}

bool is_cjk_or_fullwidth(uint32_t cp) {
    return (cp >= 0x2e80 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ||
           (cp >= 0x3000 && cp <= 0x303f) || (cp >= 0xff00 && cp <= 0xffef) ||
           (cp >= 0x20000 && cp <= 0x2ffff);
}

bool is_unicode_letter_cp(uint32_t cp) {
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
    if (cp < 0x80) return false;
    if ((cp >= 0x00c0 && cp <= 0x00d6) || (cp >= 0x00d8 && cp <= 0x00f6) || (cp >= 0x00f8 && cp <= 0x02ff)) return true;
    if ((cp >= 0x0370 && cp <= 0x052f) || (cp >= 0x0531 && cp <= 0x058f)) return true; // Greek, Cyrillic, Armenian
    if ((cp >= 0x0590 && cp <= 0x05ff) || (cp >= 0x0600 && cp <= 0x065f) || (cp >= 0x066e && cp <= 0x06ef) ||
        (cp >= 0x06fa && cp <= 0x07bf)) return true; // Hebrew, Arabic, Syriac, Thaana
    if ((cp >= 0x0900 && cp <= 0x1fff) && !(cp >= 0x0966 && cp <= 0x096f)) return true; // Indic, SE Asian, Georgian, Hangul Jamo, Latin/Greek Ext
    if (cp >= 0x3040 && cp <= 0x30ff) return true; // Hiragana, Katakana
    if (cp >= 0x3100 && cp <= 0x31bf) return true; // Bopomofo, Hangul Compat
    if ((cp >= 0x3400 && cp <= 0x4dbf) || (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff)) return true; // CJK
    if (cp >= 0xac00 && cp <= 0xd7af) return true; // Hangul syllables
    if ((cp >= 0xff21 && cp <= 0xff3a) || (cp >= 0xff41 && cp <= 0xff5a) || (cp >= 0xff66 && cp <= 0xffdc)) return true; // Fullwidth/Halfwidth letters
    if (cp >= 0x20000 && cp <= 0x2ffff) return true; // CJK Extensions B..F
    return false;
}

bool is_unicode_number_cp(uint32_t cp) {
    if (cp >= '0' && cp <= '9') return true;
    if (cp == 0x00b2 || cp == 0x00b3 || cp == 0x00b9 || (cp >= 0x00bc && cp <= 0x00be)) return true; // ² ³ ¹ ¼ ½ ¾
    if ((cp >= 0x0660 && cp <= 0x0669) || (cp >= 0x06f0 && cp <= 0x06f9)) return true; // Arabic-Indic / Extended digits
    if (cp >= 0x0966 && cp <= 0x096f) return true; // Devanagari digits
    if ((cp >= 0x2070 && cp <= 0x2089) && cp != 0x2071 && cp != 0x2072 && cp != 0x2073) return true; // Super/subscript digits
    if (cp >= 0x2150 && cp <= 0x2189) return true; // Number forms & Roman numerals
    if (cp >= 0x2460 && cp <= 0x249b) return true; // Circled / parenthesized numbers ①..⑳
    if (cp >= 0x24ea && cp <= 0x24ff) return true; // Circled zero / dingbat circled numbers
    if (cp >= 0x2776 && cp <= 0x2793) return true; // Dingbat circled digits
    if (cp >= 0xff10 && cp <= 0xff19) return true; // Fullwidth digits ０..９
    return false;
}

bool is_lowercase_letter_cp(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return true;
    if ((cp >= 0x00df && cp <= 0x00f6) || (cp >= 0x00f8 && cp <= 0x00ff)) return true;
    return false;
}

uint32_t decode_first_codepoint(std::wstring_view text) {
    if (text.empty()) return 0;
    const uint32_t first = static_cast<uint32_t>(text.front());
    if constexpr (sizeof(wchar_t) == 2) {
        if (first >= 0xd800 && first <= 0xdbff && text.size() >= 2) {
            const uint32_t second = static_cast<uint32_t>(text[1]);
            if (second >= 0xdc00 && second <= 0xdfff) {
                return 0x10000u + (((first - 0xd800u) << 10) | (second - 0xdc00u));
            }
        }
    }
    return first;
}

uint32_t decode_last_codepoint(std::wstring_view text) {
    if (text.empty()) return 0;
    const uint32_t last = static_cast<uint32_t>(text.back());
    if constexpr (sizeof(wchar_t) == 2) {
        if (last >= 0xdc00 && last <= 0xdfff && text.size() >= 2) {
            const uint32_t prev = static_cast<uint32_t>(text[text.size() - 2]);
            if (prev >= 0xd800 && prev <= 0xdbff) {
                return 0x10000u + (((prev - 0xd800u) << 10) | (last - 0xdc00u));
            }
        }
    }
    return last;
}

bool is_list_or_heading_prefix(std::wstring_view line) {
    static constexpr std::array<std::wstring_view, 13> prefixes{
        L"- ", L"* ", L"\u2022 ", L"\u00b7 ", L"# ", L"## ",
        L"1.", L"2.", L"3.", L"4.", L"\u2460", L"\u2461", L"\u2462",
    };
    return std::ranges::any_of(prefixes, [&](std::wstring_view prefix) { return line.starts_with(prefix); });
}

std::wstring_view smart_inline_joiner(std::wstring_view left, std::wstring_view right) {
    if (left.empty() || right.empty()) return {};
    const uint32_t lcp = decode_last_codepoint(left);
    const uint32_t rcp = decode_first_codepoint(right);
    if (is_cjk_or_fullwidth(lcp) || is_cjk_or_fullwidth(rcp)) return {};
    static constexpr std::wstring_view no_space_after = L"([{/\\@#\u201c\u2018";
    static constexpr std::wstring_view no_space_before = L")]}" L",.;:!?%\u201d\u2019";
    if (no_space_after.find(left.back()) != no_space_after.npos) return {};
    if (no_space_before.find(right.front()) != no_space_before.npos) return {};
    return L" ";
}

} // namespace

bool is_valid_bubble_selection(std::wstring_view raw) {
    const auto trimmed = trim_unicode_ws(raw);
    if (trimmed.empty() || trimmed.size() > 16000) return false;
    if ((trimmed.starts_with(L"~/") || trimmed.starts_with(L"~\\")) && trimmed.size() >= 3) return true;
    for (size_t i = 0; i < trimmed.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(trimmed[i]);
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < trimmed.size()) {
                const uint32_t low = static_cast<uint32_t>(trimmed[i + 1]);
                if (low >= 0xdc00 && low <= 0xdfff) {
                    cp = 0x10000u + (((cp - 0xd800u) << 10) | (low - 0xdc00u));
                    ++i;
                }
            }
        }
        if (is_unicode_letter_cp(cp) || is_unicode_number_cp(cp)) return true;
    }
    return false;
}

bool selection_has_multiple_lines(std::wstring_view raw) {
    const auto trimmed = trim_unicode_ws(raw);
    return std::ranges::any_of(trimmed, is_line_break_char);
}

std::wstring append_selection_text(std::wstring_view previous, std::wstring_view addition) {
    if (previous.empty()) return std::wstring(addition);
    if (addition.empty()) return std::wstring(previous);
    std::wstring out;
    out.reserve(previous.size() + addition.size() + 1);
    out.append(previous);
    if (!is_line_break_char(previous.back()) && !is_line_break_char(addition.front())) {
        out.push_back(L'\n');
    }
    out.append(addition);
    return out;
}

std::wstring single_line_for_copy(std::wstring_view raw) {
    if (raw.empty()) return {};
    std::vector<std::wstring_view> lines;
    size_t start = 0;
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t ch = raw[i];
        if (is_line_break_char(ch)) {
            lines.push_back(raw.substr(start, i - start));
            if (ch == L'\r' && i + 1 < raw.size() && raw[i + 1] == L'\n') ++i;
            start = i + 1;
        }
    }
    lines.push_back(raw.substr(start));

    std::wstring result;
    result.reserve(raw.size());
    std::wstring_view previous;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto line = trim_horizontal_ws(lines[i]);
        if (line.empty()) {
            previous = {};
            continue;
        }
        // Collapse consecutive Markdown hard line-break backslashes while preserving Windows paths & trailing escapes.
        if (line == L"\\" && i + 1 < lines.size() && previous.size() > 1 && previous.back() == L'\\' &&
            previous.substr(0, previous.size() - 1).find(L'\\') == std::wstring_view::npos) {
            if (!result.empty()) result.pop_back();
            previous = {};
            continue;
        }
        if (!result.empty() && is_list_or_heading_prefix(line)) {
            result.push_back(L' ');
            result.append(line);
        } else {
            const bool broken_word = previous.size() >= 2 && previous.back() == L'-' &&
                                     is_unicode_letter_cp(decode_last_codepoint(previous.substr(0, previous.size() - 1)));
            if (broken_word && !result.empty() && result.back() == L'-' &&
                !(result.size() >= 2 && result[result.size() - 2] == L'-') &&
                is_lowercase_letter_cp(decode_first_codepoint(line))) {
                result.pop_back();
            } else {
                result.append(smart_inline_joiner(result, line));
            }
            result.append(line);
        }
        previous = line;
    }
    return result;
}

std::wstring trim_terminal_selection_lines(std::wstring_view raw) {
    if (raw.empty()) return {};
    std::wstring out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        size_t line_end = i;
        while (line_end < raw.size() && raw[line_end] != L'\n' && raw[line_end] != L'\r') ++line_end;
        size_t trimmed_end = line_end;
        while (trimmed_end > i && (raw[trimmed_end - 1] == L' ' || raw[trimmed_end - 1] == L'\t')) --trimmed_end;
        out.append(raw.substr(i, trimmed_end - i));
        if (line_end < raw.size()) {
            out.push_back(raw[line_end]);
            i = line_end + 1;
        } else {
            break;
        }
    }
    return out;
}

SelectionBubbleCenteredOrder centered_selection_expansion_order(std::span<const SelectionResolvedAction> actions,
                                                                bool expanding_left) {
    const size_t count = actions.size();
    if (count <= 1) {
        return {std::vector<SelectionResolvedAction>(actions.begin(), actions.end()), 0};
    }
    std::optional<size_t> copy_idx;
    if (count % 2 == 0) {
        for (size_t i = 0; i < count; ++i) {
            if (actions[i].kind == ResolvedActionKind::Standard && actions[i].standard == SelectionActionKind::Copy) {
                copy_idx = i;
                break;
            }
        }
    }
    const bool mirrored = (copy_idx && *copy_idx == 0) || (count == 2 && copy_idx && *copy_idx == 1 && expanding_left);
    const size_t left_count = mirrored ? count / 2 : (count - 1) / 2;
    std::vector<SelectionResolvedAction> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const ptrdiff_t offset = mirrored
            ? static_cast<ptrdiff_t>(left_count) - static_cast<ptrdiff_t>(i)
            : static_cast<ptrdiff_t>(i) - static_cast<ptrdiff_t>(left_count);
        const size_t source_idx = offset > 0 ? static_cast<size_t>(offset * 2 - 1) : static_cast<size_t>(-offset * 2);
        out.push_back(actions[source_idx]);
    }
    if (copy_idx && count > 2 && (*copy_idx % 2 == 1)) {
        const size_t distance = (*copy_idx + 1) / 2;
        if (left_count >= distance && left_count + distance < count) {
            std::swap(out[left_count - distance], out[left_count + distance]);
        }
    }
    return {std::move(out), left_count};
}

Rect selection_bubble_bar_frame(Point anchor, Rect work, Point size, int gap_above, int gap_below, int margin,
                                SelectionBubblePosition position) {
    if (work.empty() || size.x <= 0 || size.y <= 0) return {};
    const int width = std::min(size.x, work.width());
    const int height = std::min(size.y, work.height());
    const int inset_x = std::min(margin, std::max(0, (work.width() - width) / 2));
    const int inset_y = std::min(margin, std::max(0, (work.height() - height) / 2));
    const Rect avail{work.left + inset_x, work.top + inset_y, work.right - inset_x, work.bottom - inset_y};

    const int above_top = anchor.y - gap_above - height;
    const int below_top = anchor.y + gap_below;
    int top = position == SelectionBubblePosition::Below
        ? ((below_top + height <= avail.bottom) ? below_top : above_top)
        : ((above_top >= avail.top) ? above_top : below_top);
    const int left = std::clamp(anchor.x - width / 2, avail.left, std::max(avail.left, avail.right - width));
    top = std::clamp(top, avail.top, std::max(avail.top, avail.bottom - height));
    return {left, top, left + width, top + height};
}

Rect selection_bubble_compact_frame(Rect bar_frame, Point compact_size) {
    if (bar_frame.empty() || compact_size.x <= 0 || compact_size.y <= 0) return {};
    const int left = bar_frame.left + (bar_frame.width() - compact_size.x) / 2;
    const int top = bar_frame.top + (bar_frame.height() - compact_size.y) / 2;
    return {left, top, left + compact_size.x, top + compact_size.y};
}

bool selection_bubble_expands_left(Rect bar_frame, Point anchor, Rect work, int edge_margin) {
    if (bar_frame.empty() || work.empty()) return false;
    if (bar_frame.right + edge_margin > work.right) return true;
    if (bar_frame.left - edge_margin < work.left) return false;
    const int bar_mid_x2 = bar_frame.left + bar_frame.right;
    const int work_mid_x2 = work.left + work.right;
    return bar_frame.right < anchor.x || (bar_frame.left <= anchor.x && bar_mid_x2 > work_mid_x2);
}

Rect selection_bubble_expanded_frame(Rect compact_frame, Point full_size, int primary_center_x, Rect work, int margin) {
    if (compact_frame.empty() || work.empty() || full_size.x <= 0 || full_size.y <= 0) return {};
    const int width = std::min(full_size.x, work.width());
    const int height = std::min(full_size.y, work.height());
    const int inset_x = std::min(margin, std::max(0, (work.width() - width) / 2));
    const int inset_y = std::min(margin, std::max(0, (work.height() - height) / 2));
    const Rect avail{work.left + inset_x, work.top + inset_y, work.right - inset_x, work.bottom - inset_y};

    const int compact_cx = compact_frame.left + compact_frame.width() / 2;
    const int compact_cy = compact_frame.top + compact_frame.height() / 2;
    const int left = std::clamp(compact_cx - primary_center_x, avail.left, std::max(avail.left, avail.right - width));
    const int top = std::clamp(compact_cy - height / 2, avail.top, std::max(avail.top, avail.bottom - height));
    return {left, top, left + width, top + height};
}

} // namespace wsnip
