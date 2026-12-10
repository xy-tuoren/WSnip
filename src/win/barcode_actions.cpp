#include "win/barcode_actions.hpp"
#include "win/shelf_items.hpp"

#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <algorithm>
#include <array>

namespace wsnip::win {
namespace {
std::wstring from_utf8(std::string_view text) {
    if (text.empty() || text.size() > 32 * 1024 || text.find('\0') != std::string_view::npos) return {};
    const auto bytes = static_cast<int>(text.size());
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    std::wstring value(static_cast<size_t>(size), L'\0');
    if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, value.data(), size);
    return value;
}

bool prefix(std::wstring_view text, std::wstring_view expected) {
    const auto size = static_cast<int>(expected.size());
    return text.size() >= expected.size() &&
        CompareStringOrdinal(text.data(), size, expected.data(), size, TRUE) == CSTR_EQUAL;
}

bool non_display_char(wchar_t c) {
    return c <= 0x20 || (c >= 0x7f && c <= 0x9f) || (c >= 0x200e && c <= 0x200f) ||
           (c >= 0x2028 && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}

std::wstring preview_text(std::wstring_view text) {
    constexpr size_t max_preview = 52;
    const auto count = std::min(text.size(), max_preview);
    std::wstring preview(text.substr(0, count));
    std::replace_if(preview.begin(), preview.end(), non_display_char, L' ');
    if (text.size() > count) {
        if (preview.back() >= 0xd800 && preview.back() <= 0xdbff) preview.pop_back();
        preview += L'…';
    }
    return preview;
}

bool link_characters(std::wstring_view value) {
    return value.size() <= 2048 && value.find_first_of(L"\\<>\"") == value.npos &&
           std::none_of(value.begin(), value.end(), non_display_char);
}

std::wstring wifi_value(std::wstring_view fields, wchar_t key) {
    while (!fields.empty()) {
        const bool wanted = fields.size() > 2 && fields[0] == key && fields[1] == L':';
        if (wanted) fields.remove_prefix(2);
        std::wstring value;
        size_t i = 0;
        while (i < fields.size() && fields[i] != L';') {
            if (fields[i] == L'\\' && i + 1 < fields.size()) ++i;
            if (wanted) value += fields[i];
            ++i;
        }
        if (wanted) return value;
        fields.remove_prefix(std::min(i + 1, fields.size()));
    }
    return {};
}
} // namespace

BarcodePayload parse_barcode_payload(std::string_view utf8) {
    BarcodePayload result;
    result.raw = from_utf8(utf8);
    result.primary_copy = result.raw;
    const auto first = result.raw.find_first_not_of(L" \t\r\n");
    if (first == result.raw.npos) return result;
    const std::wstring trimmed = result.raw.substr(first, result.raw.find_last_not_of(L" \t\r\n") - first + 1);
    result.preview = preview_text(trimmed);
    if (prefix(trimmed, L"WIFI:")) {
        const auto fields = std::wstring_view(trimmed).substr(5);
        result.kind = BarcodeContent::Wifi;
        const auto ssid = wifi_value(fields, L'S');
        result.preview = ssid.empty() ? L"Wi-Fi" : L"Wi-Fi · " + preview_text(ssid);
        if (auto password = wifi_value(fields, L'P'); !password.empty()) result.primary_copy = std::move(password);
        return result;
    }
    if ((prefix(trimmed, L"https://") || prefix(trimmed, L"http://")) && link_characters(trimmed)) {
        const auto start = trimmed.find(L':') + 3;
        const auto host = std::wstring_view(trimmed).substr(start);
        const auto authority = host.substr(0, host.find_first_of(L"/?#"));
        std::array<wchar_t, 256> hostname{};
        DWORD size = static_cast<DWORD>(hostname.size());
        if (!authority.empty() && authority.find_first_of(L"@%") == authority.npos &&
            UrlGetPartW(trimmed.c_str(), hostname.data(), &size, URL_PART_HOSTNAME, 0) == S_OK && size) {
            result.kind = BarcodeContent::Web;
            result.link = trimmed;
            result.preview.assign(hostname.data(), size);
        }
    } else if (prefix(trimmed, L"mailto:") && link_characters(trimmed)) {
        const auto address = trimmed.substr(7, trimmed.find(L'?', 7) - 7);
        const auto at = address.find(L'@');
        if (at != address.npos && at > 0 && at + 1 < address.size() && address.find(L'@', at + 1) == address.npos) {
            result.kind = BarcodeContent::Email;
            result.link = trimmed;
            result.primary_copy = address;
            result.preview = preview_text(address);
        }
    } else if (prefix(trimmed, L"tel:") && link_characters(trimmed)) {
        const auto number = trimmed.substr(4);
        if (number.find_first_of(L"0123456789") != number.npos && number.find_first_not_of(L"0123456789+-().") == number.npos) {
            result.kind = BarcodeContent::Phone;
            result.link = trimmed;
            result.primary_copy = number;
            result.preview = preview_text(number);
        }
    }
    return result;
}

const wchar_t* barcode_copy_label(const BarcodePayload& payload, bool chinese) {
    if (payload.kind == BarcodeContent::Wifi && payload.primary_copy != payload.raw)
        return chinese ? L"复制密码" : L"Copy password";
    if (payload.kind == BarcodeContent::Web) return chinese ? L"复制链接" : L"Copy link";
    return chinese ? L"复制" : L"Copy";
}

const wchar_t* barcode_open_label(const BarcodePayload& payload, bool chinese) {
    if (payload.kind == BarcodeContent::Email) return chinese ? L"写邮件" : L"Compose email";
    if (payload.kind == BarcodeContent::Phone) return chinese ? L"拨打电话" : L"Dial number";
    return chinese ? L"打开链接" : L"Open link";
}

namespace {
enum MenuAction : UINT { CopyPrimary = 1, CopyRaw, OpenTarget, HideCode, CommandsPerCode };

std::wstring menu_caption(const BarcodeHit& hit, const BarcodePayload& data) {
    std::wstring caption(hit.format.begin(), hit.format.end());
    if (!data.preview.empty()) caption += L" · " + data.preview;
    std::wstring escaped;
    for (const auto c : caption) {
        if (c == L'&') escaped += L'&';
        escaped += c;
    }
    return escaped;
}

void add_actions(HMENU menu, UINT base, const BarcodePayload& payload, bool chinese, bool allow_dismiss) {
    AppendMenuW(menu, MF_STRING, base + CopyPrimary, barcode_copy_label(payload, chinese));
    if (payload.primary_copy != payload.raw)
        AppendMenuW(menu, MF_STRING, base + CopyRaw, chinese ? L"复制完整内容" : L"Copy full content");
    if (!payload.link.empty()) AppendMenuW(menu, MF_STRING, base + OpenTarget, barcode_open_label(payload, chinese));
    if (allow_dismiss) AppendMenuW(menu, MF_STRING, base + HideCode, chinese ? L"隐藏提示" : L"Hide code");
}
} // namespace

BarcodeChoice choose_barcode_action(HWND owner, Point screen_anchor, std::span<const BarcodeHit> codes,
                                    bool chinese, bool allow_dismiss) {
    if (codes.empty() || codes.size() > max_barcode_hits) return {};
    std::vector<BarcodePayload> payloads;
    payloads.reserve(codes.size());
    for (const auto& code : codes) payloads.push_back(parse_barcode_payload(code.payload));
    const auto menu = CreatePopupMenu();
    if (!menu) return {};
    struct Destroy { HMENU menu; ~Destroy() { DestroyMenu(menu); } } destroy{menu};
    for (size_t index = 0; index < codes.size(); ++index) {
        const auto& payload = payloads[index];
        if (payload.raw.empty()) continue;
        const auto caption = menu_caption(codes[index], payload);
        const auto base = static_cast<UINT>(index) * CommandsPerCode;
        if (codes.size() == 1) {
            AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, caption.c_str());
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            add_actions(menu, base, payload, chinese, allow_dismiss);
        } else if (const auto submenu = CreatePopupMenu()) {
            add_actions(submenu, base, payload, chinese, allow_dismiss);
            if (!AppendMenuW(menu, MF_STRING | MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), caption.c_str())) DestroyMenu(submenu);
        }
    }
    if (GetMenuItemCount(menu) <= 0) return {};
    const auto result = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        screen_anchor.x, screen_anchor.y, 0, owner, nullptr));
    const size_t index = result / CommandsPerCode;
    if (!result || index >= payloads.size()) return {};
    auto& payload = payloads[index];
    switch (result % CommandsPerCode) {
    case CopyPrimary: return {BarcodeCommand::Copy, index, std::move(payload.primary_copy)};
    case CopyRaw: return {BarcodeCommand::Copy, index, std::move(payload.raw)};
    case OpenTarget: return {BarcodeCommand::Open, index, std::move(payload.link)};
    case HideCode: return {BarcodeCommand::Dismiss, index, {}};
    default: return {};
    }
}

bool run_barcode_action(HWND owner, const BarcodeChoice& choice) {
    if (choice.value.empty()) return false;
    if (choice.command == BarcodeCommand::Copy) return copy_text(owner, choice.value);
    if (choice.command == BarcodeCommand::Open)
        return reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", choice.value.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
    return false;
}

} // namespace wsnip::win
