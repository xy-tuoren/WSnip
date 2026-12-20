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
    return {std::wstring(path), {}};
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
    const auto s = strip_wrappers(trimmed, L",;!?，；！？。");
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

    for (auto& ch : candidate) if (ch == L'/') ch = L'\\';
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

    const auto split = split_source_location(candidate);
    if (auto hit = try_probe(candidate, {})) return hit;
    if (!split.location.empty()) {
        if (auto hit = try_probe(split.path, split.location)) return hit;
    }
    auto stripped = candidate;
    while (!stripped.empty() && (stripped.back() == L'.' || stripped.back() == L':')) stripped.pop_back();
    if (stripped != candidate) {
        const auto s2 = split_source_location(stripped);
        if (auto hit = try_probe(stripped, {})) return hit;
        if (!s2.location.empty()) {
            if (auto hit = try_probe(s2.path, s2.location)) return hit;
        }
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
            if (!url.empty()) leading.push_back({ResolvedActionKind::OpenUrl, kind, url, 0});
            break;
        case SelectionActionKind::OpenPath:
            if (effective_path) {
                if (effective_path->is_executable_or_restricted) {
                    leading.push_back({ResolvedActionKind::RevealInExplorer, kind, effective_path->path, 0});
                } else if (effective_path->is_directory) {
                    leading.push_back({ResolvedActionKind::OpenDirectory, kind, effective_path->path, 0});
                } else {
                    leading.push_back({ResolvedActionKind::OpenFile, kind, effective_path->path, 0});
                    leading.push_back({ResolvedActionKind::RevealInExplorer, kind, effective_path->path, 0});
                }
            }
            break;
        case SelectionActionKind::Pin:
            if (effective_path && effective_path->is_image) {
                leading.push_back({ResolvedActionKind::PinImageFile, kind, effective_path->path, 0});
            } else if (color) {
                leading.push_back({ResolvedActionKind::PinColor, kind, {}, *color});
            } else {
                regular.push_back({ResolvedActionKind::Standard, kind, {}, 0});
            }
            break;
        default:
            regular.push_back({ResolvedActionKind::Standard, kind, {}, 0});
            break;
        }
    }
    leading.insert(leading.end(), std::make_move_iterator(regular.begin()), std::make_move_iterator(regular.end()));
    return leading;
}

} // namespace wsnip
