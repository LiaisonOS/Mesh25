//
// Mesh25 — Hex.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: tiny hex <-> bytes helpers (keys/signatures are stored as hex).
//
#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <stdexcept>

namespace mesh25 {

inline std::string toHex(const unsigned char *p, size_t n)
{
    static const char *h = "0123456789abcdef";
    std::string s; s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) { s += h[p[i] >> 4]; s += h[p[i] & 0xf]; }
    return s;
}

inline std::vector<uint8_t> fromHex(const std::string &s)
{
    if (s.size() % 2) throw std::runtime_error("odd-length hex string");
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        throw std::runtime_error("invalid hex digit");
    };
    std::vector<uint8_t> v; v.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2)
        v.push_back((uint8_t)((nib(s[i]) << 4) | nib(s[i + 1])));
    return v;
}

} // namespace mesh25
