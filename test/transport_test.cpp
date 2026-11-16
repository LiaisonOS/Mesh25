//
// Mesh25 — transport_test.cpp
// Standalone (no Qt) validation of Slice 2 (Keystore) + Slice 3 (AX.25/KISS).
// See test/build-test.sh.
//
#include "../engine/Keystore.h"
#include "../engine/Packet.h"
#include "../engine/Ax25.h"
#include "../engine/KissFraming.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

using namespace mesh25;

static int fails = 0;
static void check(bool cond, const char *what)
{
    printf("  %s  %s\n", cond ? "\033[32m✓\033[0m" : "\033[31m✗\033[0m", what);
    if (!cond) ++fails;
}

// Build the full on-air byte stream for a signed Mesh25 message, then decode it.
static bool roundTrip(const Keystore &ks, const std::string &from, const std::string &to,
                      const std::string &msg, bool feedSplit)
{
    Packet p; p.message = msg; p.signature = ks.sign(from, msg);
    auto wire   = p.assemble();
    auto ax25   = ax25EncodeUi(from, to, {}, wire);
    auto kiss   = kissWrap(ax25);

    KissDecoder dec;
    std::vector<std::vector<uint8_t>> frames;
    if (feedSplit && kiss.size() > 4) {
        const size_t mid = kiss.size() / 2;        // split mid-frame across two reads
        dec.feed(kiss.data(), mid, frames);
        dec.feed(kiss.data() + mid, kiss.size() - mid, frames);
    } else {
        dec.feed(kiss, frames);
    }
    if (frames.size() != 1) return false;

    Ax25Frame af;
    if (!ax25DecodeUi(frames[0], af)) return false;
    if (af.source != from || af.dest != to) return false;
    Packet r = Packet::disassemble(af.info);
    return r.message == msg &&
           ks.verify(af.source, r.message, r.signature) == Keystore::Verification::Valid;
}

int main()
{
    printf("\n Mesh25 transport (Keystore + AX.25/KISS) validation\n");
    printf(" ---------------------------------------------------\n");

    // ---- Slice 2: Keystore ----
    char tmpl[] = "/tmp/m25ks_XXXXXX";
    int fd = mkstemp(tmpl); if (fd >= 0) close(fd);
    std::string ksPath = tmpl;
    {
        Keystore ks(ksPath);
        KeyPair me = ks.generateIdentity("VA2OPS-7");            // SSID stripped internally
        check(ks.hasPrivateKey("VA2OPS"),        "identity generated with a private key");
        check(ks.hasPrivateKey("VA2OPS-3"),      "private key found regardless of SSID");
        auto sig = ks.sign("VA2OPS", "hello");
        check(ks.verify("VA2OPS", "hello", sig) == Keystore::Verification::Valid, "own sign/verify");
        check(ks.verify("VA2OPS", "HELLO", sig) == Keystore::Verification::Invalid, "tamper -> Invalid");
        check(ks.verify("VE2XYZ", "hello", sig) == Keystore::Verification::KeyNotFound, "unknown -> KeyNotFound");
        std::vector<uint8_t> none;
        check(ks.verify("VA2OPS", "hello", none) == Keystore::Verification::NotSigned, "empty sig -> NotSigned");
        // Trust a peer (public only) and verify a message it signed.
        KeyPair peer = generateKeyPair();
        ks.addPublicKey("VE2ABC", peer.publicHex);
        auto psig = mesh25::sign("mission msg", peer.privateHex);
        check(ks.verify("VE2ABC", "mission msg", psig) == Keystore::Verification::Valid, "trusted peer verifies");
        check(!ks.hasPrivateKey("VE2ABC"),       "peer entry has no private key");
    }
    {
        Keystore reloaded(ksPath);               // persistence round-trip
        check(reloaded.hasPrivateKey("VA2OPS"),  "keystore survives save/load (identity)");
        check(reloaded.publicKeys("VE2ABC").size() == 1, "keystore survives save/load (trusted peer)");
    }
    std::remove(ksPath.c_str());

    // ---- Slice 3: AX.25 round-trip ----
    {
        Ax25Frame af;
        auto f = ax25EncodeUi("VA2OPS-7", "CQ", {"VE2RLY*", "WIDE1-1"}, {'h','i'});
        check(ax25DecodeUi(f, af), "AX.25 UI frame decodes");
        check(af.source == "VA2OPS-7" && af.dest == "CQ", "AX.25 callsigns+SSID round-trip");
        check(af.path.size() == 2 && af.path[0] == "VE2RLY*", "AX.25 digi path + used-bit round-trip");
        check(af.info.size() == 2 && af.info[0] == 'h', "AX.25 info field intact");
        Ax25Frame bad;
        check(!ax25DecodeUi({1,2,3}, bad), "runt frame rejected");
    }

    // ---- Slice 3: KISS framing, escaping, split + multi-frame ----
    {
        Keystore ks;
        ks.generateIdentity("VA2OPS");
        check(roundTrip(ks, "VA2OPS", "CQ", "clean channel test", false), "full pipeline (single read)");
        check(roundTrip(ks, "VA2OPS", "CQ", "split across two serial reads!", true),
              "full pipeline (frame SPLIT across reads) — the USB KISS bug");

        // Payload containing raw FEND/FESC must survive KISS byte-stuffing.
        std::string tricky; tricky.push_back((char)0xC0); tricky += "x";
        tricky.push_back((char)0xDB); tricky += "control \x01MESH\x01 bytes";
        check(roundTrip(ks, "VA2OPS", "NET1", tricky, false), "FEND/FESC in payload survive stuffing");

        // Two frames in one chunk.
        auto a = kissWrap(ax25EncodeUi("VA2OPS", "CQ", {}, Packet{"one", {}, false, false}.assemble()));
        auto b = kissWrap(ax25EncodeUi("VE2ABC", "CQ", {}, Packet{"two", {}, false, false}.assemble()));
        std::vector<uint8_t> both = a; both.insert(both.end(), b.begin(), b.end());
        KissDecoder dec; std::vector<std::vector<uint8_t>> frames;
        dec.feed(both, frames);
        check(frames.size() == 2, "two frames in one chunk both decode");
    }

    printf(" ---------------------------------------------------\n");
    if (fails == 0) printf(" \033[32m✅ ALL TRANSPORT TESTS PASS\033[0m\n\n");
    else            printf(" \033[31m❌ %d FAILURE(S)\033[0m\n\n", fails);
    return fails == 0 ? 0 : 1;
}
