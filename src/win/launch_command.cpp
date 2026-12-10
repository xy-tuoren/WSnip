#include "win/launch_command.hpp"
#include "win/worker_process.hpp"

#include <shlobj.h>

namespace wsnip::win {
namespace {
constexpr std::wstring_view scheme = L"wsnip:";
constexpr std::wstring_view enter_flag = L"--enter=";
constexpr auto protocol_key = L"Software\\Classes\\wsnip";
constexpr auto command_key = L"shell\\open\\command";
constexpr auto owner_name = L"WSnipProtocolVersion";
constexpr DWORD protocol_version = 1;

constexpr wchar_t canonical(wchar_t ch) {
    if (ch >= L'A' && ch <= L'Z') return ch - L'A' + L'a';
    return ch == L'_' ? L'-' : ch;
}

bool matches(std::wstring_view input, std::wstring_view token) {
    if (input.size() != token.size()) return false;
    for (size_t i = 0; i < input.size(); ++i)
        if (canonical(input[i]) != token[i]) return false;
    return true;
}

struct ActionName { std::wstring_view name; Command command; };
constexpr ActionName actions[] = {
    {L"capture", Command::Region}, {L"snip", Command::Region}, {L"shot", Command::Region}, {L"area", Command::Region},
    {L"fullscreen", Command::Fullscreen}, {L"full", Command::Fullscreen}, {L"screen", Command::Fullscreen},
    {L"delay", Command::Delay}, {L"delayed", Command::Delay}, {L"timer", Command::Delay},
    {L"pin", Command::NewPin}, {L"ocr", Command::Ocr}, {L"text", Command::Ocr},
    {L"silent-ocr", Command::SilentOcr}, {L"silentocr", Command::SilentOcr}, {L"ocr-copy", Command::SilentOcr},
    {L"translate", Command::ScreenshotTranslation}, {L"trans", Command::ScreenshotTranslation},
    {L"translate-image", Command::ScreenshotTranslation},
    {L"text-translate", Command::Translation}, {L"lookup", Command::Translation}, {L"select-trans", Command::Translation},
    {L"translate-replace", Command::Translation}, {L"replace", Command::Translation}, {L"replace-trans", Command::Translation},
    {L"long", Command::Scroll}, {L"longshot", Command::Scroll}, {L"scroll", Command::Scroll},
    {L"record", Command::Record}, {L"video", Command::Record}, {L"gif", Command::Record}, {L"mp4", Command::Record},
    {L"latex", Command::Formula}, {L"formula", Command::Formula}, {L"math", Command::Formula},
    {L"shelf", Command::OpenShelf}, {L"rack", Command::OpenShelf}, {L"tray-shelf", Command::OpenShelf}, {L"hanger", Command::OpenShelf},
    {L"settings", Command::Settings}, {L"prefs", Command::Settings}, {L"preferences", Command::Settings},
    {L"tray", Command::Tray}, {L"idle", Command::Tray},
};

std::optional<Command> find_action(std::wstring_view token) {
    for (const auto& action : actions)
        if (matches(token, action.name)) return action.command;
    return {};
}

class RegistryKey {
public:
    HKEY value{};
    ~RegistryKey() { if (value) RegCloseKey(value); }
};

bool owns_protocol(HKEY key) {
    DWORD version{}, size = sizeof(version);
    return RegGetValueW(key, nullptr, owner_name, RRF_RT_REG_DWORD, nullptr, &version, &size) == ERROR_SUCCESS &&
        version == protocol_version;
}

LSTATUS configure_protocol(HKEY key, const std::wstring& open_command, bool create) {
    if (create) {
        constexpr wchar_t description[] = L"URL:WSnip Protocol";
        constexpr wchar_t empty[] = L"";
        auto status = RegSetKeyValueW(key, nullptr, nullptr, REG_SZ, description, sizeof(description));
        if (status != ERROR_SUCCESS) return status;
        status = RegSetKeyValueW(key, nullptr, L"URL Protocol", REG_SZ, empty, sizeof(empty));
        if (status != ERROR_SUCCESS) return status;
        status = RegSetKeyValueW(key, nullptr, owner_name, REG_DWORD, &protocol_version, sizeof(protocol_version));
        if (status != ERROR_SUCCESS) return status;
    }
    return RegSetKeyValueW(key, command_key, nullptr, REG_SZ, open_command.c_str(),
                           static_cast<DWORD>((open_command.size() + 1) * sizeof(wchar_t)));
}

} // namespace

bool has_launch_scheme(std::wstring_view argument) {
    return matches(argument.substr(0, scheme.size()), scheme);
}

std::optional<Command> launch_uri(std::wstring_view uri) {
    if (!has_launch_scheme(uri)) return {};
    uri.remove_prefix(scheme.size());
    if (!uri.starts_with(L"//")) return {};
    uri.remove_prefix(2);
    if (uri.starts_with(L'/')) uri.remove_prefix(1);
    if (uri.ends_with(L'/')) uri.remove_suffix(1);
    // A URI supplies one action only. No paths, arguments, or escaped data are accepted.
    const auto action = find_action(uri);
    if (action == Command::Fullscreen) return Command::Region;
    if (action == Command::Record) return Command::RecordControls;
    return action;
}

std::optional<Command> launch_flag(std::wstring_view flag) {
    if (matches(flag.substr(0, enter_flag.size()), enter_flag)) return find_action(flag.substr(enter_flag.size()));
    if (!flag.starts_with(L"--")) return {};
    flag.remove_prefix(2);
    if (matches(flag, L"translate")) return Command::Translation;
    if (matches(flag, L"pin-clipboard")) return Command::PastePin;
    if (matches(flag, L"repeat")) return Command::Repeat;
    return find_action(flag);
}

bool can_forward_launch_command(WPARAM value) {
    if (value > static_cast<WPARAM>(Command::Tray)) return false;
    switch (static_cast<Command>(value)) {
    case Command::Region: case Command::NewPin: case Command::PastePin: case Command::Fullscreen: case Command::Delay:
    case Command::Repeat: case Command::Settings: case Command::Scroll: case Command::Record: case Command::OpenShelf:
    case Command::Ocr: case Command::Formula: case Command::Translation: case Command::ScreenshotTranslation:
    case Command::SilentOcr: case Command::RecordControls:
        return true;
    default:
        return false;
    }
}

LSTATUS set_launch_protocol(bool enabled) {
    LSTATUS status{};
    if (enabled) {
        const auto executable = current_executable();
        if (executable.empty()) return ERROR_BAD_PATHNAME;
        const auto command = L"\"" + executable + L"\" --open-uri \"%1\"";
        DWORD disposition{};
        {
            RegistryKey key;
            status = RegCreateKeyExW(HKEY_CURRENT_USER, protocol_key, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_CREATE_SUB_KEY,
                                     nullptr, &key.value, &disposition);
            if (status != ERROR_SUCCESS) return status;
            if (disposition != REG_CREATED_NEW_KEY && !owns_protocol(key.value)) return ERROR_ALREADY_EXISTS;
            status = configure_protocol(key.value, command, disposition == REG_CREATED_NEW_KEY);
        }
        if (status != ERROR_SUCCESS && disposition == REG_CREATED_NEW_KEY) RegDeleteTreeW(HKEY_CURRENT_USER, protocol_key);
    } else {
        {
            RegistryKey key;
            status = RegOpenKeyExW(HKEY_CURRENT_USER, protocol_key, 0, KEY_QUERY_VALUE, &key.value);
            if (status == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
            if (status != ERROR_SUCCESS) return status;
            if (!owns_protocol(key.value)) return ERROR_ALREADY_EXISTS;
        }
        status = RegDeleteTreeW(HKEY_CURRENT_USER, protocol_key);
    }
    if (status == ERROR_SUCCESS) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return status;
}

} // namespace wsnip::win
