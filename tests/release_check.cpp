#include "loopback_http.hpp"
#include "win/release_check.hpp"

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
        std::cout << "Stable release checks, trusted pages, conditional requests and request limits passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
