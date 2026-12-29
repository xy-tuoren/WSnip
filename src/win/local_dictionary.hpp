#pragma once

#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

namespace wsnip::win {

enum class DictionaryStatus { Match, NoMatch, Unavailable, Canceled };

struct DictionaryEntry {
    std::wstring word;
    std::wstring pronunciation;
    std::wstring definition;
};

struct DictionaryResult {
    DictionaryStatus status{DictionaryStatus::Unavailable};
    DictionaryEntry entry;
};

std::wstring dictionary_query(std::wstring_view input);
std::wstring automatic_dictionary_query(std::wstring_view input);
DictionaryResult lookup_dictionary(const std::filesystem::path& path, std::wstring_view word, std::stop_token stop = {});

} // namespace wsnip::win
