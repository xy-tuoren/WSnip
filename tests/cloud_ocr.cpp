#include "loopback_http.hpp"

#include "win/ocr_service.hpp"
#include "win/service_fields.hpp"

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <iostream>
#include <map>

using namespace wsnip::win;
using wsnip::tests::LoopbackHttp;
using wsnip::tests::check;
using wsnip::tests::write_all;
using namespace std::chrono_literals;

namespace {
const wsnip::Image source(48, 42, 0xff2387b9u);
constexpr auto json_ok = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n";
std::string_view payload(std::string_view request) {
    const auto start = request.find("\r\n\r\n");
    return start == request.npos ? std::string_view{} : request.substr(start + 4);
}

std::string header(std::string_view request, std::string_view name) {
    auto at = request.find("\r\n");
    while (at != request.npos) {
        request.remove_prefix(at + 2);
        at = request.find("\r\n");
        if (at == 0) break;
        const auto field = request.substr(0, at);
        const auto colon = field.find(": ");
        if (colon == name.size() && _strnicmp(field.data(), name.data(), name.size()) == 0) return std::string(field.substr(colon + 2));
    }
    return {};
}

std::map<std::string, std::string> form_values(std::string_view data) {
    const auto decode = [](std::string_view encoded) {
        std::string result;
        for (size_t i = 0; i < encoded.size(); ++i) {
            if (encoded[i] == '%' && encoded.size() - i >= 3) {
                unsigned ch{};
                const auto first = encoded.data() + i + 1;
                if (std::from_chars(first, first + 2, ch, 16).ptr == first + 2) {
                    result += static_cast<char>(ch);
                    i += 2;
                    continue;
                }
            }
            result += encoded[i] == '+' ? ' ' : encoded[i];
        }
        return result;
    };
    std::map<std::string, std::string> fields;
    while (!data.empty()) {
        const auto delimiter = data.find('&');
        const auto pair = data.substr(0, delimiter);
        const auto equals = pair.find('=');
        if (equals != pair.npos) fields[std::string(pair.substr(0, equals))] = decode(pair.substr(equals + 1));
        if (delimiter == data.npos) break;
        data.remove_prefix(delimiter + 1);
    }
    return fields;
}

std::string sha256(std::string_view message, std::string_view key = {}) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, key.empty() ? 0 : BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return {};
    std::string digest(32, '\0');
    const auto status = BCryptHash(algorithm, reinterpret_cast<UCHAR*>(const_cast<char*>(key.data())), static_cast<ULONG>(key.size()),
        reinterpret_cast<UCHAR*>(const_cast<char*>(message.data())), static_cast<ULONG>(message.size()),
        reinterpret_cast<UCHAR*>(digest.data()), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return status < 0 ? std::string{} : digest;
}

std::string hex(std::string_view bytes) {
    std::string result;
    constexpr std::string_view digits = "0123456789abcdef";
    for (const unsigned char byte : bytes) { result += digits[byte / 16]; result += digits[byte % 16]; }
    return result;
}

ServiceUrl url(const LoopbackHttp& server, std::wstring_view path) { return parse_service_url(server.origin() + std::wstring(path)); }

void baidu() {
    OcrServiceConfig config;
    config.account = L"mock+id";
    config.secret = L"mock&secret";
    LoopbackHttp auth([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"access_token":"token+/=","expires_in":3600})");
    }, [](std::string_view req) {
        return req.starts_with("POST /oauth/2.0/token?grant_type=client_credentials&client_id=mock%2Bid&client_secret=mock%26secret HTTP/") &&
            payload(req).empty();
    });
    LoopbackHttp ocr([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"words_result":[{"words":"百度"},{"words":"  indented"}]})");
    }, [](std::string_view req) {
        return req.starts_with("POST /rest/2.0/ocr/v1/accurate_basic?access_token=token%2B%2F%3D HTTP/") &&
            header(req, "Content-Type") == "application/x-www-form-urlencoded" &&
            form_values(payload(req))["image"].starts_with("iVBORw0KGgo");
    });
    const auto result = request_ocr_service(OcrService::Baidu, config, url(ocr, L"/rest/2.0/ocr/v1/accurate_basic"),
        url(auth, L"/oauth/2.0/token"), source, {});
    check(auth.request_received() && ocr.request_received() && result.request.status == ServiceStatus::Complete &&
        result.text == L"百度\r\n  indented", "Baidu authenticates before posting the form and transcribes ordered lines");

    LoopbackHttp denied([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"error":"invalid_client"})");
    }, {});
    LoopbackHttp unused([](SOCKET) {}, {});
    const auto failure = request_ocr_service(OcrService::Baidu, config, url(unused, L"/ocr"), url(denied, L"/auth"), source, {});
    check(denied.request_received() && !unused.request_received() && failure.request.status == ServiceStatus::InvalidResponse &&
        failure.text.empty(), "Baidu must not send the image after failed authentication");
}

void tencent() {
    OcrServiceConfig config;
    config.account = L"fixture-id";
    config.secret = L"fixture-secret";
    config.region = L"ap-shanghai";
    LoopbackHttp ocr([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"Response":{"TextDetections":[{"DetectedText":"腾讯"},{"DetectedText":"TC3"}]}})");
    }, [](std::string_view req) {
        const auto body = payload(req);
        const auto stamp = header(req, "X-TC-Timestamp");
        if (!req.starts_with("POST / HTTP/") || !body.starts_with(R"({"ImageBase64":"iVBORw0KGgo)") ||
            header(req, "X-TC-Action") != "GeneralAccurateOCR" || header(req, "X-TC-Version") != "2018-11-19" ||
            header(req, "X-TC-Region") != "ap-shanghai" || header(req, "Content-Type") != "application/json; charset=utf-8" ||
            req.find("fixture-secret") != req.npos || stamp.empty() || stamp.find_first_not_of("0123456789") != stamp.npos) return false;
        std::time_t timestamp{};
        std::tm time{};
        char day[11]{};
        if (std::from_chars(stamp.data(), stamp.data() + stamp.size(), timestamp).ec != std::errc{} ||
            gmtime_s(&time, &timestamp) != 0 || std::strftime(day, sizeof(day), "%Y-%m-%d", &time) != 10) return false;
        const std::string scope = std::string(day) + "/ocr/tc3_request";
        const auto canonical = "POST\n/\n\ncontent-type:application/json; charset=utf-8\nhost:ocr.tencentcloudapi.com\n\ncontent-type;host\n" + hex(sha256(body));
        const auto signed_data = "TC3-HMAC-SHA256\n" + stamp + "\n" + scope + "\n" + hex(sha256(canonical));
        const auto signing_key = sha256("tc3_request", sha256("ocr", sha256(day, "TC3fixture-secret")));
        return header(req, "Authorization") == "TC3-HMAC-SHA256 Credential=fixture-id/" + scope +
            ", SignedHeaders=content-type;host, Signature=" + hex(sha256(signed_data, signing_key));
    });
    const auto result = request_ocr_service(OcrService::Tencent, config, url(ocr, L"/"), {}, source, {});
    check(ocr.request_received() && result.request.status == ServiceStatus::Complete && result.text == L"腾讯\r\nTC3",
        "Tencent signs the exact UTF-8 payload and parses the detection array");
}

void service_fields() {
    std::wstring printable;
    std::string expected = "prefix";
    for (int ch = '!'; ch <= '~'; ++ch) {
        printable += static_cast<wchar_t>(ch);
        expected += static_cast<char>(ch);
    }
    std::string actual = "prefix";
    check(append_token_bytes(actual, printable) && actual == expected &&
        service_token(printable, printable.size()) && !service_token(printable, printable.size() - 1),
        "All printable token characters survive the checked conversion up to the configured limit");
    constexpr std::wstring_view invalid[] = {L"", L"a b", L"bad\r\n", L"ab\u0141", L"a\x7f", {L"ab\0cd", 5}};
    for (const auto token : invalid)
        check(!append_token_bytes(actual, token) && actual == expected,
            "Reject an invalid token before appending any bytes, even when its low byte would be printable");
    const auto guid = request_guid();
    const auto another = request_guid();
    check(guid.size() == 36 && guid[8] == '-' && guid[13] == '-' && guid[18] == '-' && guid[23] == '-' &&
        guid.find_first_not_of("0123456789abcdefABCDEF-") == guid.npos && another.size() == 36 && another != guid,
        "Request salts use fresh UUIDs with no braces");
}

void youdao() {
    OcrServiceConfig config;
    config.account = L"fixture+app&%=";
    config.secret = L"fixture-secret";
    LoopbackHttp ocr([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"errorCode":"0","Result":{"regions":[{"lines":[{"text":"有道"},{"text":"first"}]},{"lines":[{"text":"second"}]}]}})");
    }, [](std::string_view req) {
        if (!req.starts_with("POST /ocrapi HTTP/") || req.find("fixture-secret") != req.npos) return false;
        auto fields = form_values(payload(req));
        const auto img = fields["img"];
        if (!img.starts_with("iVBORw0KGgo") || img.size() <= 20 || fields["langType"] != "auto" ||
            fields["appKey"] != "fixture+app&%=" || fields["signType"] != "v3" || fields["detectType"] != "10012" ||
            fields["docType"] != "json" || fields["imageType"] != "1" || fields["salt"].size() != 36 || fields["curtime"].empty()) return false;
        const auto input = img.substr(0, 10) + std::to_string(img.size()) + img.substr(img.size() - 10);
        return fields["sign"] == hex(sha256(fields["appKey"] + input + fields["salt"] + fields["curtime"] + "fixture-secret"));
    });
    const auto result = request_ocr_service(OcrService::Youdao, config, url(ocr, L"/ocrapi"), {}, source, {});
    check(ocr.request_received() && result.request.status == ServiceStatus::Complete && result.text == L"有道\r\nfirst\r\nsecond",
        "Youdao sends a signed v3 request and flattens nested regions in reading order");
}

void custom() {
    OcrServiceConfig config;
    config.body = LR"({"image":"{{image_data_uri}}","b64":"{{image_base64}}"})";
    config.response_path = L"pages.0.data.*.text";
    config.headers = LR"({"Authorization":"Bearer fixture-header","Content-Type":"application/vnd.ocr+json"})";
    LoopbackHttp ocr([](SOCKET client) {
        write_all(client, json_ok);
        write_all(client, R"({"pages":[{"data":[{"text":"自定义"},{"text":["line 2","  line 3"]}]},{"data":[{"text":"not requested"}]}]})");
    }, [](std::string_view req) {
        return req.starts_with("POST /local/ocr?lang=auto HTTP/") && header(req, "Authorization") == "Bearer fixture-header" &&
            header(req, "Content-Type") == "application/vnd.ocr+json" && payload(req).starts_with(R"({"image":"data:image/png;base64,iVBORw0KGgo)") &&
            payload(req).find(R"(,"b64":"iVBORw0KGgo)") != req.npos && payload(req).find("{{image_") == req.npos;
    });
    config.endpoint = ocr.origin() + L"/local/ocr?lang=auto";
    const auto result = request_ocr_service(OcrService::Custom, config, parse_service_url(config.endpoint), {}, source, {});
    check(ocr.request_received() && result.request.status == ServiceStatus::Complete && result.text == L"自定义\r\nline 2\r\n  line 3",
        "Custom OCR substitutes both placeholders, posts configured headers, and follows numeric and wildcard indices");
    config.headers = LR"({"Authorization":"Bearer wrong\r\nExtra: value"})";
    check(!valid_ocr_service_config(OcrService::Custom, config), "Custom header values cannot introduce header boundaries");
    config.headers = LR"({"Host":"elsewhere.invalid"})";
    check(!valid_ocr_service_config(OcrService::Custom, config), "Custom headers cannot override the destination host");
    config.headers.clear();
    config.body.clear();
    config.endpoint = L"http://example.com/unsafe";
    check(!valid_ocr_service_config(OcrService::Custom, config), "Unencrypted traffic is limited to the local machine");

    LoopbackHttp plain([](SOCKET client) {
        write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nConnection: close\r\n\r\n");
        write_all(client, "本机\nplain");
    }, [](std::string_view request) { return payload(request).starts_with(R"({"base64":"iVBORw0KGgo)"); });
    config.endpoint = plain.origin() + L"/plain";
    const auto raw = request_ocr_service(OcrService::Custom, config, parse_service_url(config.endpoint), {}, source, {});
    check(plain.request_received() && raw.request.status == ServiceStatus::Complete && raw.text == L"本机\r\nplain",
        "Custom OCR accepts plain UTF-8 and defaults to a Base64 JSON request");
}

void cancel() {
    OcrServiceConfig config;
    std::stop_source stop;
    LoopbackHttp waiting([&](SOCKET client) {
        write_all(client, json_ok);
        stop.request_stop();
        std::this_thread::sleep_for(50ms);
    }, {});
    config.endpoint = waiting.origin() + L"/cancel";
    const auto result = request_ocr_service(OcrService::Custom, config, parse_service_url(config.endpoint), {}, source, stop.get_token());
    check(waiting.request_received() && result.request.status == ServiceStatus::Canceled && result.text.empty(),
        "Canceling cloud OCR interrupts the in-flight HTTP read");
}
} // namespace

int main() {
    WSADATA ws{};
    if (WSAStartup(MAKEWORD(2, 2), &ws) != 0) return 1;
    struct Cleanup { ~Cleanup() { WSACleanup(); } } cleanup;
    try {
        service_fields();
        baidu();
        tencent();
        youdao();
        custom();
        cancel();
        std::cout << "Cloud OCR protocol tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
