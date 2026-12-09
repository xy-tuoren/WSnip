#include "win/release_check.hpp"

#include "win/service_json.hpp"

#include <algorithm>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t response_limit = 512 * 1024;
constexpr std::wstring_view release_page = L"https://github.com/xy-tuoren/WSnip/releases/tag/";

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
    return StableRelease{*version, std::move(tag), std::move(etag)};
}

ReleaseResult compare(const ReleaseVersion& installed, StableRelease stable) {
    const auto status = stable.version > installed ? ReleaseStatus::Available : ReleaseStatus::Current;
    return {status, std::move(stable)};
}
} // namespace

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
