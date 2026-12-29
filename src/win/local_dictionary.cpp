#include "win/local_dictionary.hpp"
#include "win/service_json.hpp"

#include <windows.h>
#include <array>
#include <fstream>

namespace wsnip::win {
namespace {
constexpr size_t word_limit = 72;
constexpr size_t file_limit = 32ull * 1024 * 1024;
constexpr size_t line_limit = 8192;
constexpr size_t match_limit = 4;
constexpr auto query_space = L" \t\r\n\u3000";

bool append_match(DictionaryEntry& entry, std::string_view line, std::wstring_view word) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty() || line.size() > line_limit || line.front() == '#' || line.find('\0') != line.npos) return false;
    const auto separator = line.find('\t');
    if (separator == line.npos || separator == 0 || separator > word_limit * 4) return false;
    std::array<wchar_t, word_limit> headword;
    const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), static_cast<int>(separator),
                                            headword.data(), static_cast<int>(headword.size()));
    if (!length || CompareStringOrdinal(headword.data(), length, word.data(), static_cast<int>(word.size()), TRUE) != CSTR_EQUAL)
        return false;
    line.remove_prefix(separator + 1);
    const auto tab = line.find('\t');
    const auto definition = wide(tab == line.npos ? line : line.substr(tab + 1));
    if (definition.find_first_not_of(query_space) == definition.npos) return false;
    const auto phonetic = tab == line.npos ? std::wstring{} : wide(line.substr(0, tab));
    if (entry.word.empty()) {
        entry.word.assign(headword.data(), length);
        entry.pronunciation = phonetic;
    } else {
        // Additional senses can have a different reading. Keep it with its own text.
        entry.definition += L"\r\n\r\n";
        if (!phonetic.empty()) entry.definition += phonetic + L"\r\n";
    }
    entry.definition += definition;
    return true;
}
} // namespace

std::wstring dictionary_query(std::wstring_view input) {
    const auto first = input.find_first_not_of(query_space);
    if (first == input.npos) return {};
    const auto text = input.substr(first, input.find_last_not_of(query_space) - first + 1);
    if (text.size() > word_limit || text.find_first_of(L"\r\n\t") != text.npos || text.find(L'\0') != text.npos) return {};
    return std::wstring(text);
}

std::wstring automatic_dictionary_query(std::wstring_view input) {
    auto query = dictionary_query(input);
    if (query.empty() || query.size() > 40 || query.find_first_of(L"\"();<=>[]`{}@/\\") != query.npos ||
        (query.size() >= 4 && CompareStringOrdinal(query.data(), 4, L"www.", 4, TRUE) == CSTR_EQUAL)) return {};
    size_t words{};
    bool in_word = false;
    for (const auto ch : query) {
        const bool letter_or_punctuation = ch != L' ' && ch != L'\u3000';
        if (letter_or_punctuation && !in_word && ++words > 3) return {};
        in_word = letter_or_punctuation;
    }
    std::array<WORD, 40> types;
    if (!GetStringTypeW(CT_CTYPE1, query.data(), static_cast<int>(query.size()), types.data())) return {};
    for (size_t i = 0; i < query.size(); ++i) if (types[i] & C1_ALPHA) return query;
    return {};
}

DictionaryResult lookup_dictionary(const std::filesystem::path& path, std::wstring_view word, std::stop_token stop) {
    if (stop.stop_requested()) return {DictionaryStatus::Canceled, {}};
    if (word.empty() || word.size() > word_limit) return {DictionaryStatus::NoMatch, {}};
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || !size || size > file_limit) return {};
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};

    DictionaryEntry entry;
    std::array<char, 32 * 1024> buffer;
    std::string line;
    size_t matches{}, bytes_read{};
    bool first_line = true, oversized = false;
    const auto finish_line = [&] {
        std::string_view text(line);
        if (first_line && text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
        first_line = false;
        if (!oversized && append_match(entry, text, word)) ++matches;
        line.clear();
        oversized = false;
    };
    while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
        if (stop.stop_requested()) return {DictionaryStatus::Canceled, {}};
        const auto count = static_cast<size_t>(input.gcount());
        bytes_read += count;
        if (bytes_read > file_limit) return {};
        std::string_view remaining(buffer.data(), count);
        while (!remaining.empty()) {
            const auto newline = remaining.find('\n');
            const auto segment = remaining.substr(0, newline);
            if (line.size() + segment.size() > line_limit + 4) oversized = true;
            if (!oversized) line.append(segment);
            if (newline == remaining.npos) break;
            finish_line();
            if (matches == match_limit) break;
            remaining.remove_prefix(newline + 1);
        }
        if (matches == match_limit) break;
    }
    if (input.bad() || (!input.eof() && input.fail())) return {};
    if (stop.stop_requested()) return {DictionaryStatus::Canceled, {}};
    if (matches < match_limit && !line.empty()) finish_line();
    return {matches ? DictionaryStatus::Match : DictionaryStatus::NoMatch, std::move(entry)};
}

} // namespace wsnip::win
