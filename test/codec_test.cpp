//
// Mesh25 — codec_test.cpp
// Standalone (no Qt) validation of the native codec + Ed25519 signing.
// Build:  g++ -std=c++17 test/codec_test.cpp engine/Crypto.cpp
//              engine/Compression.cpp engine/Packet.cpp -lssl -lcrypto -lz -o /tmp/m25test
// Run:    /tmp/m25test     (exit 0 = all pass)
// (see test/build-test.sh)
//
#include "../engine/Crypto.h"
#include "../engine/Packet.h"
#include "../engine/Compression.h"
#include <cstdio>
#include <string>

using namespace mesh25;

static int fails = 0;
static void check(bool cond, const char *what)
{
    printf("  %s  %s\n", cond ? "\033[32m✓\033[0m" : "\033[31m✗\033[0m", what);
    if (!cond) ++fails;
}

int main()
{
    printf("\n Mesh25 codec + Ed25519 validation\n ---------------------------------\n");

    // 1) Identity
    KeyPair kp = generateKeyPair();
    printf("  pub  = %s\n  priv = %s\n", kp.publicHex.c_str(), kp.privateHex.c_str());
    check(kp.publicHex.size() == 64,  "public key is 32 bytes (64 hex)");
    check(kp.privateHex.size() == 64, "private seed is 32 bytes (64 hex)");

    // 2) Sign / verify
    const std::string msg = "CQ CQ de Mesh25 — the quick brown fox 0123456789 éàü";
    auto sig = sign(msg, kp.privateHex);
    check(sig.size() == 64,                         "signature is 64 bytes (Ed25519)");
    check(verify(msg, sig, kp.publicHex),           "valid signature verifies");
    check(!verify(msg + "x", sig, kp.publicHex),    "tampered message rejected");
    KeyPair other = generateKeyPair();
    check(!verify(msg, sig, other.publicHex),       "wrong key rejected");

    // 3) Signed packet round-trip
    {
        Packet p; p.message = msg; p.signature = sig;
        auto wire = p.assemble();
        printf("  signed wire = %zu bytes (plaintext %zu)\n", wire.size(), msg.size());
        Packet r = Packet::disassemble(wire);
        check(r.message == msg,                     "signed packet: message round-trips");
        check(r.signature == sig,                   "signed packet: signature round-trips");
        check(r.isSigned,                           "signed packet: flag set");
        check(verify(r.message, r.signature, kp.publicHex), "signed packet: verifies after decode");
    }

    // 4) Unsigned packet + compression on repetitive traffic
    {
        std::string big;
        for (int i = 0; i < 40; ++i) big += "NET CONTROL ALL STATIONS STANDBY ";
        Packet p; p.message = big;
        auto wire = p.assemble();
        printf("  compressible %zu bytes -> wire %zu bytes\n", big.size(), wire.size());
        check(wire.size() < big.size(),             "repetitive text is compressed smaller");
        Packet r = Packet::disassemble(wire);
        check(r.message == big,                     "compressed packet round-trips exactly");
        check(r.compressed,                         "compressed flag set");
        check(!r.isSigned,                          "unsigned packet has no signature");
    }

    // 5) Short message: compression shouldn't bloat it (falls back to raw)
    {
        Packet p; p.message = "hi";
        auto wire = p.assemble();
        Packet r = Packet::disassemble(wire);
        check(r.message == "hi" && !r.compressed,   "tiny message stored raw (no deflate bloat)");
    }

    // 6) Binary-safe payload (our app protocol uses \x01 control sentinels)
    {
        std::string ctrl = std::string("\x01MESH\x01") + "id\x01" + "2\x01" + "A\x01" + "C\x01\x01hello";
        Packet p; p.message = ctrl; p.signature = sign(ctrl, kp.privateHex);
        Packet r = Packet::disassemble(p.assemble());
        check(r.message == ctrl,                    "control-char payload survives intact");
        check(verify(r.message, r.signature, kp.publicHex), "control-char payload verifies");
    }

    // 7) Corrupt frame is rejected, not crashed
    {
        bool threw = false;
        try { Packet::disassemble({0x00, 0x01, 0x02}); } catch (...) { threw = true; }
        check(threw,                                "garbage frame throws (no crash)");
    }

    printf(" ---------------------------------\n");
    if (fails == 0) printf(" \033[32m✅ ALL CODEC TESTS PASS\033[0m\n\n");
    else            printf(" \033[31m❌ %d FAILURE(S)\033[0m\n\n", fails);
    return fails == 0 ? 0 : 1;
}
