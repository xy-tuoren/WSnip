#pragma once

#include "win/service_http.hpp"

#include <array>
#include <optional>

namespace wsnip::win {

using ReleaseVersion = std::array<unsigned, 3>;
std::optional<ReleaseVersion> parse_release_version(std::wstring_view text);
std::wstring_view installed_release_version();

struct StableRelease {
    ReleaseVersion version{};
    std::wstring tag;
    std::wstring etag;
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
