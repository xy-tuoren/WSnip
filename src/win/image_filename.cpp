#include "win/image_io.hpp"

namespace wsnip::win {
namespace {

std::wstring padded(unsigned number, size_t width) {
    auto value = std::to_wstring(number);
    if (value.size() < width) value.insert(0, width - value.size(), L'0');
    return value;
}

bool device_name(std::wstring_view stem) {
    auto name = std::wstring(stem.substr(0, stem.find(L'.')));
    while (!name.empty() && name.back() == L' ') name.pop_back();
    for (auto& letter : name)
        if (letter >= L'a' && letter <= L'z') letter -= L'a' - L'A';
    constexpr std::array simple{L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"};
    if (std::find(simple.begin(), simple.end(), name) != simple.end()) return true;
    return name.size() == 4 && (name.starts_with(L"COM") || name.starts_with(L"LPT")) &&
           std::wstring_view(L"123456789\u00b9\u00b2\u00b3").find(name.back()) != std::wstring_view::npos;
}

} // namespace

std::wstring image_filename(std::wstring_view pattern, SYSTEMTIME time, Point size, ImageFormat format,
                            bool add_milliseconds) {
    const auto first = pattern.find_first_not_of(L" \t\r\n");
    const auto last = pattern.find_last_not_of(L" \t\r\n");
    pattern = first == std::wstring_view::npos ? std::wstring_view(default_image_template) : pattern.substr(first, last - first + 1);
    pattern = pattern.substr(0, image_template_limit);
    const auto year = padded(time.wYear, 4), month = padded(time.wMonth, 2), day = padded(time.wDay, 2);
    const auto hour = padded(time.wHour, 2), minute = padded(time.wMinute, 2), second = padded(time.wSecond, 2);
    const auto millis = padded(time.wMilliseconds, 3);
    const auto date = year + month + day;
    const auto clock = hour + minute + second;
    const std::pair<std::wstring_view, std::wstring> fields[]{
        {L"{date}", date}, {L"{time}", clock}, {L"{yyyy}", year}, {L"{MM}", month}, {L"{dd}", day},
        {L"{HH}", hour}, {L"{mm}", minute}, {L"{ss}", second}, {L"{SSS}", millis},
        {L"{w}", std::to_wstring(size.x)}, {L"{h}", std::to_wstring(size.y)},
    };

    std::wstring stem(pattern);
    for (const auto& [token, value] : fields) {
        for (auto i = stem.find(token); i != std::wstring::npos; i = stem.find(token, i + value.size()))
            stem.replace(i, token.size(), value);
    }
    constexpr std::wstring_view forbidden = L"<>:\"/\\|?*";
    for (auto& ch : stem)
        if (ch < 32 || forbidden.find(ch) != std::wstring_view::npos) ch = L'-';
    const auto start = stem.find_first_not_of(L". ");
    if (start == std::wstring::npos) stem = L"WSnip-" + date + L"-" + clock;
    else stem = stem.substr(start, image_template_limit);
    while (!stem.empty() && (stem.back() == L'.' || stem.back() == L' ' ||
           (stem.back() >= 0xd800 && stem.back() <= 0xdbff))) stem.pop_back();
    if (stem.empty()) stem = L"WSnip-" + date + L"-" + clock;
    if (device_name(stem)) stem.insert(0, L"WSnip-");
    if (add_milliseconds && pattern.find(L"{SSS}") == std::wstring_view::npos) stem += L"-" + millis;
    return stem + L"." + extension(format);
}

} // namespace wsnip::win
