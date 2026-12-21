#include "win/release_check.hpp"

#include "win/service_json.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t response_limit = 512 * 1024;
constexpr std::wstring_view release_page = L"https://github.com/xy-tuoren/WSnip/releases/tag/";
constexpr std::wstring_view release_download = L"https://github.com/xy-tuoren/WSnip/releases/download/";

std::optional<ReleaseAsset> parse_asset(json::IJsonObject& release, std::wstring_view tag) {
    const HString assets_key(L"assets"), size_key(L"size");
    ComPtr<json::IJsonArray> assets;
    ComPtr<ABI::Windows::Foundation::Collections::IVector<json::IJsonValue*>> items;
    UINT32 count{};
    if (FAILED(release.GetNamedArray(assets_key.value, &assets)) || !assets || FAILED(assets.As(&items)) ||
        !items || FAILED(items->get_Size(&count))) return {};
    const auto name = release_asset_name();
    const auto url = std::wstring(release_download) + std::wstring(tag) + L"/" + std::wstring(name);
    std::optional<ReleaseAsset> result;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<json::IJsonObject> item;
        if (FAILED(assets->GetObjectAt(i, &item)) || !item || json_string(*item.Get(), L"name") != name) continue;
        if (result || json_string(*item.Get(), L"state") != L"uploaded" ||
            json_string(*item.Get(), L"browser_download_url") != url) return {};
        const auto digest = json_string(*item.Get(), L"digest");
        if (!digest.starts_with(L"sha256:")) return {};
        const auto sha256 = parse_release_digest(std::wstring_view(digest).substr(7));
        double bytes{};
        if (!sha256 || FAILED(item->GetNamedNumber(size_key.value, &bytes)) ||
            !(bytes >= 1 && bytes <= release_asset_limit) || std::floor(bytes) != bytes) return {};
        result = ReleaseAsset{url, *sha256, static_cast<size_t>(bytes)};
    }
    return result;
}

bool usable_etag(std::wstring_view value) {
    if (value.starts_with(L"W/")) value.remove_prefix(2);
    if (value.size() < 2 || value.size() > 250 || value.front() != L'"' || value.back() != L'"') return false;
    return std::ranges::all_of(value.substr(1, value.size() - 2), [](wchar_t character) {
        return character >= 0x21 && character < 0x7f && character != L'"';
    });
}

bool published_stable(json::IJsonObject& object) {
    const HString draft(L"draft"), prerelease(L"prerelease");
    boolean is_draft{}, is_prerelease{};
    return SUCCEEDED(object.GetNamedBoolean(draft.value, &is_draft)) && !is_draft &&
           SUCCEEDED(object.GetNamedBoolean(prerelease.value, &is_prerelease)) && !is_prerelease;
}

std::wstring clean_release_notes(std::wstring_view raw) {
    std::wstring out;
    out.reserve(std::min<size_t>(raw.size() + 64, 4096));
    bool line_start = true;
    for (size_t i = 0; i < raw.size() && out.size() < 3950; ++i) {
        const wchar_t ch = raw[i];
        if (ch == L'\r') {
            if (i + 1 < raw.size() && raw[i + 1] == L'\n') ++i;
            out += L"\r\n";
            line_start = true;
            continue;
        }
        if (ch == L'\n') {
            out += L"\r\n";
            line_start = true;
            continue;
        }
        if (line_start && ch == L'#') {
            while (i < raw.size() && (raw[i] == L'#' || raw[i] == L' ')) ++i;
            --i;
            line_start = false;
            continue;
        }
        if (ch == L'*' && i + 1 < raw.size() && raw[i + 1] == L'*') {
            ++i;
            line_start = false;
            continue;
        }
        out.push_back(ch);
        line_start = false;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\r' || out.back() == L'\n')) out.pop_back();
    return out;
}

std::optional<StableRelease> parse_stable_release(std::string_view body, std::wstring etag) {
    const auto text = wide(body);
    if (text.empty() || text.find(L'\0') != text.npos) return {};
    const auto initialized = RoInitialize(RO_INIT_MULTITHREADED);
    struct Apartment { bool owned; ~Apartment() { if (owned) RoUninitialize(); } } apartment{SUCCEEDED(initialized)};
    if (!apartment.owned && initialized != RPC_E_CHANGED_MODE) return {};
    const auto factory = service_json_factory();
    const auto object = factory ? parse_json_object(*factory.Get(), text) : nullptr;
    if (!object || !published_stable(*object.Get())) return {};
    auto tag = json_string(*object.Get(), L"tag_name");
    const auto version = tag.starts_with(L'v') ? parse_release_version(std::wstring_view(tag).substr(1)) : std::nullopt;
    if (!version) return {};
    if (!usable_etag(etag)) etag.clear();
    auto asset = parse_asset(*object.Get(), tag);
    auto notes = clean_release_notes(json_string(*object.Get(), L"body"));
    return StableRelease{*version, std::move(tag), std::move(etag), std::move(asset), std::move(notes)};
}

ReleaseResult compare(const ReleaseVersion& installed, StableRelease stable) {
    const auto status = stable.version > installed ? ReleaseStatus::Available : ReleaseStatus::Current;
    return {status, std::move(stable)};
}
} // namespace

std::wstring_view release_asset_name() {
#if defined(_M_ARM64) || defined(__aarch64__)
    return L"WSnip-windows-ARM64.exe";
#else
    return L"WSnip-windows-x64.exe";
#endif
}

std::optional<ReleaseDigest> parse_release_digest(std::wstring_view text) {
    ReleaseDigest digest{};
    if (text.size() != 2 * digest.size()) return {};
    const auto nibble = [](wchar_t ch) {
        if (ch >= L'0' && ch <= L'9') return ch - L'0';
        if (ch >= L'a' && ch <= L'f') return ch - L'a' + 10;
        if (ch >= L'A' && ch <= L'F') return ch - L'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < digest.size(); ++i) {
        const auto high = nibble(text[2 * i]);
        const auto low = nibble(text[2 * i + 1]);
        if (high < 0 || low < 0) return {};
        digest[i] = static_cast<unsigned char>((high << 4) | low);
    }
    return digest;
}

ServiceUrl release_download_redirect(std::wstring_view location) {
    auto url = parse_service_url(location);
    if (!url.secure || url.port != 443 ||
        (url.host != L"release-assets.githubusercontent.com" && url.host != L"github-releases.githubusercontent.com") ||
        !url.path.starts_with(L"/github-production-release-asset/")) return {};
    return url;
}

std::optional<ReleaseVersion> parse_release_version(std::wstring_view text) {
    ReleaseVersion result{};
    for (size_t i = 0; i < result.size(); ++i) {
        const auto separator = text.find(L'.');
        const bool last = i == result.size() - 1;
        if ((separator == text.npos) != last) return {};
        const auto part = text.substr(0, separator);
        if (part.empty() || part.size() > 5 || (part.size() > 1 && part.front() == L'0')) return {};
        unsigned value{};
        for (const auto ch : part) {
            if (ch < L'0' || ch > L'9') return {};
            value = value * 10 + static_cast<unsigned>(ch - L'0');
        }
        if (value > 65535) return {};
        result[i] = value;
        if (!last) text.remove_prefix(separator + 1);
    }
    return result;
}

std::wstring_view installed_release_version() { return WSNIP_VERSION; }

std::wstring StableRelease::page() const { return std::wstring(release_page) + tag; }

ReleaseResult check_stable_release(const ServiceUrl& endpoint, const std::optional<StableRelease>& cached, std::stop_token stop) {
    const auto installed = parse_release_version(installed_release_version());
    if (!installed || stop.stop_requested()) return {};
    std::wstring headers = L"Accept: application/vnd.github+json\r\n";
    const bool has_validator = cached && usable_etag(cached->etag);
    if (has_validator) headers += L"If-None-Match: " + cached->etag + L"\r\n";
    const auto response = get_service(endpoint, headers, response_limit, stop);
    if (stop.stop_requested()) return {};
    if (response.result.status == ServiceStatus::HttpError) {
        if (response.result.http_status == 304 && has_validator) return compare(*installed, *cached);
        if (response.result.http_status == 404) return {ReleaseStatus::NotPublished, {}};
        return {};
    }
    if (response.result.status != ServiceStatus::Complete || response.result.http_status != 200) return {};
    auto stable = parse_stable_release(response.body, response.etag);
    return stable ? compare(*installed, std::move(*stable)) : ReleaseResult{};
}

} // namespace wsnip::win
