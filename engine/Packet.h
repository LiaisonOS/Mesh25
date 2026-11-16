//
// Mesh25 — Packet.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: the Mesh25 on-air frame carried in an AX.25 UI info field.
//
//   Wire layout:
//     [0] 0x4D 'M'   magic
//     [1] 0x35 '5'   magic
//     [2] version    (0x01)
//     [3] flags      bit0 = compressed, bit1 = signed
//     if signed:  [1 byte signature length][signature bytes]   (Ed25519 = 64)
//     payload:    DEFLATE(message)  if compressed, else raw UTF-8 message
//
// The signature is computed over the PLAINTEXT message (not the compressed
// bytes), so verification is independent of whether we compressed.
//
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace mesh25 {

class Packet {
public:
    std::string          message;             // UTF-8 payload (plaintext)
    std::vector<uint8_t> signature;           // empty = unsigned

    // Set after disassemble() for introspection.
    bool compressed = false;
    bool isSigned   = false;

    // Serialize to the on-air byte layout (compresses if it actually helps).
    std::vector<uint8_t> assemble() const;

    // Parse an on-air frame. Throws std::runtime_error on a malformed frame.
    static Packet disassemble(const std::vector<uint8_t> &data);

    static constexpr uint8_t kMagic0  = 0x4D;  // 'M'
    static constexpr uint8_t kMagic1  = 0x35;  // '5'
    static constexpr uint8_t kVersion = 0x01;
    static constexpr uint8_t kFlagCompressed = 0x01;
    static constexpr uint8_t kFlagSigned     = 0x02;
};

} // namespace mesh25
