#include "win/local_dictionary.hpp"

#include <windows.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace wsnip::win;

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct FixtureFile {
    std::filesystem::path path;

    FixtureFile() {
        wchar_t folder[MAX_PATH]{}, filename[MAX_PATH]{};
        const auto length = GetTempPathW(MAX_PATH, folder);
        check(length > 0 && length < MAX_PATH && GetTempFileNameW(folder, L"dic", 0, filename), "Create dictionary fixture");
        path = filename;
    }

    ~FixtureFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    void write(std::string_view contents) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        file.close();
        check(static_cast<bool>(file), "Write dictionary fixture");
    }
};

void queries() {
    check(dictionary_query(L" \r\n ice cream \t") == L"ice cream", "Trim the surroundings of a single line");
    check(dictionary_query(L"  \u3000海洋\r\n") == L"海洋", "Trim ideographic whitespace");
    check(dictionary_query(L"two\nlines").empty() && dictionary_query(L"two\ttokens").empty() &&
        dictionary_query(std::wstring(73, L'x')).empty() && dictionary_query(std::wstring_view(L"a\0b", 3)).empty(),
        "Reject multiline, tab-separated, oversized and NUL-containing terms");
    check(automatic_dictionary_query(L"海洋") == L"海洋" && automatic_dictionary_query(L"ice cream cone") == L"ice cream cone",
        "Recognize Chinese and short English phrases for automatic lookup");
    for (auto input : {L"today is very windy outside", L"http://example.invalid", L"WWW.example.invalid", L"guest@example.invalid",
                       L"C:\\folder", L"call(2)", L"123", L"one\ntwo"})
        check(automatic_dictionary_query(input).empty(), "Skip prose, links, expressions and non-words in automatic lookup");
}

void read_dictionary() {
    FixtureFile file;
    file.write("\xef\xbb\xbf" "Apple\t/ˈæpəl/\t苹果\r\n"
               "#Apple\tcomment\napple\t \nAPPLE\tfruit\nApple\t\xc0\xaf\n"
               "Apple\tfruit tree\napple\tapple wood\napple\textra sense\n"
               "café\tcoffeehouse\n海洋\tocean");
    const auto apple = lookup_dictionary(file.path, L"aPpLe");
    check(apple.status == DictionaryStatus::Match && apple.entry.word == L"Apple" &&
        apple.entry.pronunciation == L"/ˈæpəl/" &&
        apple.entry.definition == L"苹果\r\n\r\nfruit\r\n\r\nfruit tree\r\n\r\napple wood",
        "Skip malformed lines and combine up to four definitions with Unicode phonetics");
    check(lookup_dictionary(file.path, L"CAFÉ").entry.definition == L"coffeehouse" &&
        lookup_dictionary(file.path, L"海洋").entry.definition == L"ocean" &&
        lookup_dictionary(file.path, L"not found").status == DictionaryStatus::NoMatch,
        "Match accented headwords case-insensitively and read a final Chinese entry without a newline");

    file.write("lead\t/liːd/\tguide\nlead\t/led/\tmetal\n");
    const auto lead = lookup_dictionary(file.path, L"lead");
    check(lead.entry.pronunciation == L"/liːd/" && lead.entry.definition == L"guide\r\n\r\n/led/\r\nmetal",
        "Keep the first pronunciation in the header and subsequent readings with their definitions");

    const auto oversized = "Apple\t" + std::string(32760, 'a') + '\n';
    constexpr char embedded_nul[] = "Apple\tbad\0data\n";
    file.write(oversized + "Apple\tvalid\n" + std::string(embedded_nul, sizeof(embedded_nul) - 1));
    const auto bounded = lookup_dictionary(file.path, L"apple");
    check(bounded.status == DictionaryStatus::Match && bounded.entry.pronunciation.empty() && bounded.entry.definition == L"valid",
        "Skip oversized and NUL-containing lines and reassemble a split entry");

    std::stop_source cancel;
    cancel.request_stop();
    check(lookup_dictionary(file.path, L"apple", cancel.get_token()).status == DictionaryStatus::Canceled, "Honor cancellation");
    std::filesystem::resize_file(file.path, (32ull << 20) + 1);
    check(lookup_dictionary(file.path, L"apple").status == DictionaryStatus::Unavailable, "Reject files beyond 32 MiB");
    file.write("");
    check(lookup_dictionary(file.path, L"apple").status == DictionaryStatus::Unavailable, "Report empty dictionaries");
    auto missing = file.path;
    missing += L".missing";
    check(lookup_dictionary(missing, L"apple").status == DictionaryStatus::Unavailable, "Report missing dictionaries");
}
} // namespace

int main() {
    try {
        queries();
        read_dictionary();
        std::cout << "Dictionary input, case-insensitive UTF-8 entries, cancellation and limits passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
