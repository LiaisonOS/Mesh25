//
// Mesh25 — Compression.h   (raw DEFLATE via zlib)
// Author : Sylvain Deguire (VA2OPS)
//
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace mesh25 {

// Raw DEFLATE (no zlib/gzip header) at best compression — airtime is precious.
std::vector<uint8_t> deflateRaw(const std::string &data);
std::string          inflateRaw(const std::vector<uint8_t> &data);   // throws on corrupt input

} // namespace mesh25
