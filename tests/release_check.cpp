#include "loopback_http.hpp"
#include "win/release_check.hpp"
#include "win/service_json.hpp"

#include <iostream>

using namespace wsnip::win;
using namespace wsnip::tests;

namespace {
constexpr std::string_view published = R"({"tag_name":"v65535.0.0","draft":false,"prerelease":false,"html_url":"https://example.invalid/another-repo"})";

ReleaseResult fixture(std::string_view code, std::string_view body, std::string_view headers = {},
                      const std::optional<StableRelease>& cached = {}, bool has_etag = false) {
    std::string expected_request = "GET /repos/xy-tuoren/WSnip/releases/latest HTTP/1.1\r\n";
    LoopbackHttp server([&](SOCKET client) {
        const auto response = "HTTP/1.1 " + std::string(code) + "\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n" + std::string(headers) + "\r\n" + std::string(body);
        write_all(client, response);
    }, [&](std::string_view request) {
        return request.starts_with(expected_request) && request.find("application/vnd.github+json") != request.npos &&
            (request.find("If-None-Match: W/\"fixture\"") != request.npos) == has_etag &&
            request.find("Authorization:") == request.npos && request.ends_with("\r\n\r\n");
    });
    const auto endpoint = parse_service_url(server.origin() + L"/repos/xy-tuoren/WSnip/releases/latest");
    auto result = check_stable_release(endpoint, cached, {});
    server.join();
    check(server.request_received(), "Send a bodyless, conditional GET without credentials");
    return result;
}

void check_release_assets() {
    const std::string x64 = "WSnip-windows-x64.exe", arm64 = "WSnip-windows-ARM64.exe";
#if defined(_M_ARM64) || defined(__aarch64__)
    const auto& name = arm64;
    const auto& other = x64;
#else
    const auto& name = x64;
    const auto& other = arm64;
#endif
    check(release_asset_name() == wide(name), "Match the published executable name for this build architecture");
    constexpr auto prefix = "https://github.com/xy-tuoren/WSnip/releases/download/v65535.0.0/";
    const auto url = prefix + name;
    const std::string hex = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
    const auto asset = [&](std::string_view href, std::string_view size, std::string_view digest, const std::string& file = {}) {
        return "{\"name\":\"" + (file.empty() ? name : file) + "\",\"state\":\"uploaded\",\"size\":" + std::string(size) +
            ",\"digest\":\"sha256:" + std::string(digest) + "\",\"browser_download_url\":\"" + std::string(href) + "\"}";
    };
    const auto release = [&](std::string assets) {
        return fixture("200 OK", std::string(published.substr(0, published.size() - 1)) + ",\"assets\":[" + assets + "]}");
    };
    const auto valid = asset(url, "50000", hex);
    const auto foreign = asset(prefix + other, "51000", hex, other);
    const auto with_asset = release(foreign + "," + valid);
    check(with_asset.status == ReleaseStatus::Available && with_asset.stable && with_asset.stable->asset &&
          with_asset.stable->asset->url == wide(url) && with_asset.stable->asset->bytes == 50000 &&
          with_asset.stable->asset->sha256[0] == 0xab, "The native asset must provide a valid digest, size and exact URL");
    for (const auto& invalid : {foreign, asset(prefix + other, "50000", hex), asset("https://example.invalid/" + name, "50000", hex),
         asset(url + "?wrong", "50000", hex), asset(url, "12.5", hex), asset(url, "0", hex),
         asset(url, "33554433", hex), asset(url, "50000", "not-a-checksum"), valid + "," + valid}) {
        const auto result = release(invalid);
        check(result.status == ReleaseStatus::Available && result.stable && !result.stable->asset,
              "Incomplete, ambiguous or foreign assets fall back to the release page");
    }
    check(release_download_redirect(L"https://release-assets.githubusercontent.com/github-production-release-asset/123/test?k=v").secure,
          "Allow the GitHub release CDN");
    for (auto location : {L"http://release-assets.githubusercontent.com/github-production-release-asset/123/test",
         L"https://release-assets.githubusercontent.com.attacker.invalid/github-production-release-asset/123/test",
         L"https://release-assets.githubusercontent.com:8443/github-production-release-asset/123/test",
         L"https://release-assets.githubusercontent.com/elsewhere", L"/github-production-release-asset/123/test"})
        check(release_download_redirect(location).host.empty(), "Reject an insecure or foreign download redirect");
}

void check_release_workflow() {
    const auto older = parse_release_version(L"1.9.0");
    const auto newer = parse_release_version(L"1.10.0");
    check(older && newer && *older < *newer && parse_release_version(installed_release_version()), "Compare version components numerically");
    for (const auto input : {L"1.0", L"1.0.0.0", L"1.0.0-rc.1", L" 1.0.0", L"1.00.0", L"1.0.65536", L"1.0.%2f"})
        check(!parse_release_version(input), "Reject noncanonical release version components");
    const auto update = fixture("200 OK", published, "ETag: W/\"fixture\"\r\n");
    check(update.status == ReleaseStatus::Available && update.stable && update.stable->etag == L"W/\"fixture\"" &&
          update.stable->page() == L"https://github.com/xy-tuoren/WSnip/releases/tag/v65535.0.0", "Pin the known repository and preserve a valid ETag");
    const auto unmodified = fixture("304 Not Modified", "", "", update.stable, true);
    check(unmodified.status == ReleaseStatus::Available && unmodified.stable && unmodified.stable->tag == update.stable->tag,
          "304 reuses the previously validated release");
    check(fixture("304 Not Modified", "").status == ReleaseStatus::Error, "304 without a validated response is unusable");
    const auto missing = fixture("404 Not Found", "{}", "", update.stable, true);
    check(missing.status == ReleaseStatus::NotPublished && !missing.stable, "404 clears a stale release");
    auto contaminated = update.stable;
    contaminated->etag = L"\"first\"\r\nX-Other: yes";
    check(fixture("304 Not Modified", "", "", contaminated).status == ReleaseStatus::Error, "Never forward a malformed validator");
    check(fixture("200 OK", R"({"tag_name":"v0.0.0","draft":false,"prerelease":false})").status == ReleaseStatus::Current,
          "Ignore older stable versions");
    for (const auto body : {R"({"tag_name":"v2.0.0","draft":true,"prerelease":false})", R"({"tag_name":"v2.0.0","draft":false,"prerelease":true})",
                            R"({"tag_name":"v2.0.0","draft":false})", R"({"tag_name":"v2.0.0/../../external","draft":false,"prerelease":false})"})
        check(fixture("200 OK", body).status == ReleaseStatus::Error, "Reject drafts, prereleases, incomplete fields and unsafe tags");
    check(fixture("302 Found", "", "Location: https://example.invalid/foreign\r\n").status == ReleaseStatus::Error, "Don't follow an update metadata redirect");
    check(fixture("202 Accepted", published).status == ReleaseStatus::Error, "Only accept successful 200 release metadata");
    check(fixture("200 OK", std::string(512 * 1024 + 1, ' ')).status == ReleaseStatus::Error, "Bound release metadata size");
    std::stop_source canceled;
    canceled.request_stop();
    check(check_stable_release(parse_service_url(release_endpoint), {}, canceled.get_token()).status == ReleaseStatus::Error,
          "Cancel before issuing the update request");
}
} // namespace

int main() {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock)) return 1;
    struct SocketScope { ~SocketScope() { WSACleanup(); } } socket_scope;
    try {
        check_release_workflow();
        check_release_assets();
        std::cout << "Stable release metadata, conditional requests, native assets and trusted redirects passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
