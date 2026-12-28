#include "win/selection_app.hpp"
#include "win/service_sha256.hpp"
#include "win/translation_selection.hpp"

#include <algorithm>

namespace wsnip::win {
namespace {
constexpr auto rule_key = L"Software\\WSnip\\SelectionApps";

bool valid_id(const SelectionApp& app) {
    return app.id.size() == 64 && app.id.find_first_not_of(L"0123456789abcdef") == std::wstring::npos;
}
} // namespace

std::optional<SelectionApp> selection_app_from_path(std::wstring_view path) {
    // Never identify by basename, foreground title, or a recyclable process id.
    if (path.size() < 7 || path.size() >= 32768 || path[1] != L':' || path[2] != L'\\' ||
        path.find(L'\0') != path.npos || private_translation_image(path)) return {};
    const auto leaf = path.substr(path.find_last_of(L'\\') + 1);
    if (leaf.size() <= 4 || CompareStringOrdinal(leaf.data() + leaf.size() - 4, 4, L".exe", 4, TRUE) != CSTR_EQUAL)
        return {};
    const auto name = leaf.substr(0, leaf.size() - 4);
    if (std::ranges::any_of(name, [](wchar_t ch) {
        return ch < 32 || (ch >= 0x202a && ch <= 0x202e) || (ch >= 0x2066 && ch <= 0x2069);
    })) return {};
    const int length = static_cast<int>(path.size());
    const int count = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, path.data(), length, nullptr, 0, nullptr, nullptr, 0);
    if (count <= 0) return {};
    std::wstring normalized(count, L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, path.data(), length, normalized.data(), count,
                      nullptr, nullptr, 0) != count) return {};
    ShaDigest digest;
    if (!Sha256{}.hash({reinterpret_cast<const char*>(normalized.data()), normalized.size() * sizeof(wchar_t)}, digest))
        return {};
    const auto hash = digest.hex();
    return SelectionApp{std::wstring(hash.begin(), hash.end()), std::wstring(name)};
}

std::optional<SelectionApp> selection_app(DWORD process) {
    if (!process || process == GetCurrentProcessId()) return {};
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (!handle) return {};
    wchar_t path[32768];
    DWORD length = static_cast<DWORD>(std::size(path));
    const auto ok = QueryFullProcessImageNameW(handle, 0, path, &length);
    CloseHandle(handle);
    return ok ? selection_app_from_path({path, length}) : std::nullopt;
}

SelectionRule selection_rule(const SelectionApp& app) {
    if (!valid_id(app)) return SelectionRule::Disabled;
    DWORD value{}, size = sizeof(value);
    const auto result = RegGetValueW(HKEY_CURRENT_USER, rule_key, app.id.c_str(), RRF_RT_REG_DWORD,
                                     nullptr, &value, &size);
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return SelectionRule::Unknown;
    return result == ERROR_SUCCESS && value == 1 ? SelectionRule::Enabled : SelectionRule::Disabled;
}

bool set_selection_rule(const SelectionApp& app, bool enable) {
    if (!valid_id(app)) return false;
    const DWORD value = enable ? 1 : 0;
    return RegSetKeyValueW(HKEY_CURRENT_USER, rule_key, app.id.c_str(), REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}

bool take_selection_suggestion(const SelectionApp& app) {
    return selection_rule(app) == SelectionRule::Unknown && set_selection_rule(app, false);
}

} // namespace wsnip::win
