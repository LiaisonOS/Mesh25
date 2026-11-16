//
// Mesh25 — Ax25.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: AX.25 UI frame encode/decode (the RF addressing layer — a radio
//          standard, not chattervox). Mesh25 carries its Packet bytes in the
//          info field. Routing is done in the Mesh25 app layer, so the AX.25
//          digipeater path is usually empty, but we support it for TNC compat.
//
//   UI frame: [dest 7][source 7][digi 7]*[control 0x03][pid 0xF0][info...]
//   Each address: 6 chars << 1, then an SSID byte (0xE0 | ssid<<1 | lastFlag).
//
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace mesh25 {

struct Ax25Frame {
    std::string              source;   // "CALL" or "CALL-SSID"
    std::string              dest;     // "   "  "
    std::vector<std::string> path;     // digipeaters (used hops carry a trailing '*')
    std::vector<uint8_t>     info;     // payload (a Mesh25 Packet)
};

// Encode a UI frame.
std::vector<uint8_t> ax25EncodeUi(const std::string &source, const std::string &dest,
                                  const std::vector<std::string> &path,
                                  const std::vector<uint8_t> &info);

// Decode a UI frame. Returns false if it isn't a well-formed AX.25 UI frame.
bool ax25DecodeUi(const std::vector<uint8_t> &ax25, Ax25Frame &out);

} // namespace mesh25
