#pragma once

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <string>
#include <string_view>

namespace wsnip::win {

struct ShaDigest {
    std::array<UCHAR, 32> bytes{};
    ~ShaDigest() { SecureZeroMemory(bytes.data(), bytes.size()); }
    std::string hex() const {
        constexpr auto digits = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2);
        for (const auto byte : bytes) {
            out += digits[byte >> 4];
            out += digits[byte & 15];
        }
        return out;
    }
};

class Sha256 {
public:
    explicit Sha256(bool keyed = false) {
        if (BCryptOpenAlgorithmProvider(&handle_, BCRYPT_SHA256_ALGORITHM, nullptr, keyed ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0) < 0)
            handle_ = nullptr;
    }
    ~Sha256() { if (handle_) BCryptCloseAlgorithmProvider(handle_, 0); }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    bool hash(std::string_view text, ShaDigest& out, const UCHAR* key = nullptr, ULONG key_size = 0) const {
        return handle_ && BCryptHash(handle_, const_cast<UCHAR*>(key), key_size,
            reinterpret_cast<UCHAR*>(const_cast<char*>(text.data())), static_cast<ULONG>(text.size()),
            out.bytes.data(), static_cast<ULONG>(out.bytes.size())) >= 0;
    }
private:
    BCRYPT_ALG_HANDLE handle_{};
};

} // namespace wsnip::win
