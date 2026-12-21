#pragma once

#include "win/service_http.hpp"

#include <array>
#include <optional>

namespace wsnip::win {

using ReleaseVersion = std::array<unsigned, 3>;
std::optional<ReleaseVersion> parse_release_version(std::wstring_view text);
std::wstring_view installed_release_version();

using ReleaseDigest = std::array<unsigned char, 32>;
inline constexpr size_t release_asset_limit = 32 * 1024 * 1024;
std::optional<ReleaseDigest> parse_release_digest(std::wstring_view digest);
std::wstring_view release_asset_name();
ServiceUrl release_download_redirect(std::wstring_view location);

struct ReleaseAsset {
    std::wstring url;
    ReleaseDigest sha256{};
    size_t bytes{};
};

struct StableRelease {
    ReleaseVersion version{};
    std::wstring tag;
    std::wstring etag;
    std::optional<ReleaseAsset> asset;
    std::wstring notes;
    std::wstring page() const;
};

inline constexpr std::wstring_view release_endpoint = L"https://api.github.com/repos/xy-tuoren/WSnip/releases/latest";

enum class ReleaseStatus { Error, NotPublished, Current, Available };
struct ReleaseResult {
    ReleaseStatus status{ReleaseStatus::Error};
    std::optional<StableRelease> stable;
};

ReleaseResult check_stable_release(const ServiceUrl& endpoint, const std::optional<StableRelease>& cached, std::stop_token stop);

} // namespace wsnip::win
