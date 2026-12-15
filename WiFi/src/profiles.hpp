#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
namespace wifi {

struct Profile {
    std::string ssid; // Raw bytes, including any embedded NUL.
    std::string psk;  // Empty for open networks. The derived key is still a secret.
};

namespace profile_detail {

constexpr char hex[] = "0123456789abcdef";

inline bool valid(const Profile& p) {
    return !p.ssid.empty() && p.ssid.size() <= 32 &&
           (p.psk.empty() || (p.psk.size() == 64 && p.psk.find_first_not_of(hex) == std::string::npos));
}

// No stable libcrypto in the native Android API. Restrict this to the two
// fixed-size SHA-1 blocks needed by WPA2, never general-purpose password storage.
using State = std::array<uint32_t, 5>;
using Block = std::array<uint8_t, 64>;
using Digest = std::array<uint8_t, 20>;

inline uint32_t rotate(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32 - n));
}

// SHA-1 compression, FIPS 180-4 section 6.1.2.
inline State compress(State s, const Block& input) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        const auto* p = input.data() + 4 * i;
        w[i] = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    for (int i = 16; i < 80; ++i)
        w[i] = rotate(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    auto [a, b, c, d, e] = s;
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d);         k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d;                  k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else             { f = b ^ c ^ d;                  k = 0xca62c1d6; }
        const uint32_t next = rotate(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotate(b, 30);
        b = a;
        a = next;
    }
    return {s[0] + a, s[1] + b, s[2] + c, s[3] + d, s[4] + e};
}

// HMAC-SHA1 (RFC 2104). Messages are either SSID || INT(i) or a previous digest.
inline Digest finish(const State& prefix, const uint8_t* bytes, size_t length) {
    Block block{};
    std::memcpy(block.data(), bytes, length);
    block[length] = 0x80;
    const size_t bits = (64 + length) * 8;
    block[62] = uint8_t(bits >> 8);
    block[63] = uint8_t(bits);
    const State state = compress(prefix, block);
    Digest result{};
    for (size_t i = 0; i < result.size(); ++i)
        result[i] = uint8_t(state[i / 4] >> (24 - 8 * (i % 4)));
    return result;
}

// WPA2 uses PBKDF2 (RFC 8018 section 5.2), 4096 iterations, 32 bytes.
inline std::string derive_key(const std::string& ssid, const std::string& password) {
    constexpr State init{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    Block pad;
    pad.fill(0x36);
    for (size_t i = 0; i < password.size(); ++i) pad[i] ^= uint8_t(password[i]);
    const State inner = compress(init, pad);
    for (auto& b : pad) b ^= 0x36 ^ 0x5c;
    const State outer = compress(init, pad);
    auto hmac = [&](const uint8_t* data, size_t len) {
        const Digest d = finish(inner, data, len);
        return finish(outer, d.data(), d.size());
    };
    std::array<uint8_t, 36> salt{};
    std::memcpy(salt.data(), ssid.data(), ssid.size());
    std::string psk;
    psk.reserve(64);
    for (uint8_t i = 1; i <= 2; ++i) {
        salt[ssid.size() + 3] = i;
        Digest u = hmac(salt.data(), ssid.size() + 4);
        Digest t = u;
        for (int j = 1; j < 4096; ++j) {
            u = hmac(u.data(), u.size());
            for (size_t k = 0; k < t.size(); ++k) t[k] ^= u[k];
        }
        for (uint8_t byte : t) {
            if (psk.size() == 64) break;
            psk += hex[byte >> 4];
            psk += hex[byte & 15];
        }
    }
    return psk;
}

} // namespace profile_detail

inline bool make_profile(const std::string& ssid, const std::string& password, Profile& result) {
    if (ssid.empty() || ssid.size() > 32) return false;
    Profile p{ssid, {}};
    if (password.size() == 64) {
        p.psk = password;
        for (char& c : p.psk) if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!profile_detail::valid(p)) return false;
    } else if (!password.empty()) {
        if (password.size() < 8 || password.size() > 63) return false;
        for (unsigned char c : password) if (c < 0x20 || c > 0x7e) return false;
        p.psk = profile_detail::derive_key(ssid, password);
    }
    result = std::move(p);
    return true;
}

} // namespace wifi
