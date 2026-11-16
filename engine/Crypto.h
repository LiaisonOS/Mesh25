//
// Mesh25 — Crypto.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Ed25519 identity + signing for Mesh25. Modern, fast, deterministic,
//          64-byte signatures / 32-byte keys. Clean-sheet (NOT chattervox's
//          legacy P-192) — we own the format, no on-air interop to preserve.
//
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace mesh25 {

struct KeyPair {
    std::string publicHex;    // 32 bytes -> 64 hex chars
    std::string privateHex;   // 32-byte seed -> 64 hex chars
};

// Generate a fresh Ed25519 identity.
KeyPair generateKeyPair();

// Sign the message bytes with a private-seed hex. Returns a 64-byte signature.
std::vector<uint8_t> sign(const std::string &message, const std::string &privateHex);

// Verify a signature over message with a public-key hex.
bool verify(const std::string &message, const std::vector<uint8_t> &signature,
            const std::string &publicHex);

// Short, human-readable fingerprint of a public key (SHA-256 → "A1B2-C3D4"),
// for operators to confirm a key over voice.
std::string fingerprint(const std::string &publicHex);

} // namespace mesh25
