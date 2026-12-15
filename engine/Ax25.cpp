//
// Mesh25 — Ax25.cpp
//
#include "Ax25.h"
#include <cctype>

namespace mesh25 {

// Encode one 7-byte address block. ssidBase: 0xE0 for the dest (C-bit set),
// 0x60 for the source (C-bit clear — the AX.25 v2 command frame; both bits
// set is a combination no standard gear sends, and the Kenwood APRS stack
// REFUSED such frames on the bench 2026-12-11; BlueMap's proven frames and
// the HTs' own use one-set/one-clear). Digis: 0x60 not yet repeated, 0xE0
// (H-bit) once used. lastAddr sets the address-extension bit.
static void encodeCall(std::vector<uint8_t> &out, const std::string &callSsid,
                       bool lastAddr, uint8_t ssidBase)
{
    std::string base = callSsid;
    int ssid = 0;
    const auto dash = callSsid.find('-');
    if (dash != std::string::npos) {
        base = callSsid.substr(0, dash);
        ssid = std::atoi(callSsid.c_str() + dash + 1);
    }
    for (char &c : base) c = (char)std::toupper((unsigned char)c);
    if (base.size() > 6) base.resize(6);
    while (base.size() < 6) base.push_back(' ');
    if (ssid < 0)  ssid = 0;
    if (ssid > 15) ssid = 15;

    for (int i = 0; i < 6; ++i)
        out.push_back((uint8_t)((uint8_t)base[i] << 1));
    out.push_back((uint8_t)(ssidBase | (uint8_t)(ssid << 1) | (lastAddr ? 0x01 : 0x00)));
}

// Decode one 7-byte address block. Sets *last from the extension bit, *used
// from the H-bit (0x80).
static std::string decodeCall(const uint8_t *addr, bool &last, bool &used)
{
    std::string base;
    for (int i = 0; i < 6; ++i) {
        char c = (char)(addr[i] >> 1);
        if (c > ' ' && c < 0x7F) base.push_back(c);
    }
    const uint8_t ssidByte = addr[6];
    const int ssid = (ssidByte >> 1) & 0x0F;
    last = (ssidByte & 0x01) != 0;
    used = (ssidByte & 0x80) != 0;
    if (base.empty()) return std::string();
    if (ssid) base += "-" + std::to_string(ssid);
    return base;
}

std::vector<uint8_t> ax25EncodeUi(const std::string &source, const std::string &dest,
                                  const std::vector<std::string> &path,
                                  const std::vector<uint8_t> &info)
{
    std::vector<uint8_t> f;
    const bool noDigis = path.empty();
    encodeCall(f, dest,   false,   0xE0);
    encodeCall(f, source, noDigis, 0x60);
    for (size_t i = 0; i < path.size() && i < 8; ++i) {
        std::string hop = path[i];
        bool used = false;
        if (!hop.empty() && hop.back() == '*') { used = true; hop.pop_back(); }
        encodeCall(f, hop, i == path.size() - 1, used ? 0xE0 : 0x60);
    }
    f.push_back(0x03);   // UI control
    f.push_back(0xF0);   // PID: no layer-3
    f.insert(f.end(), info.begin(), info.end());
    return f;
}

bool ax25DecodeUi(const std::vector<uint8_t> &ax25, Ax25Frame &out)
{
    if (ax25.size() < 16) return false;             // 7+7+1+1 minimum
    out = Ax25Frame{};

    bool last = false, used = false;
    out.dest = decodeCall(&ax25[0], last, used);
    if (out.dest.empty()) return false;
    size_t off = 7;
    out.source = decodeCall(&ax25[off], last, used);
    if (out.source.empty()) return false;
    off += 7;

    int hops = 0;
    while (!last && hops < 8 && off + 7 <= ax25.size()) {
        const std::string call = decodeCall(&ax25[off], last, used);
        if (!call.empty()) out.path.push_back(used ? call + "*" : call);
        off += 7;
        ++hops;
    }
    if (off + 2 > ax25.size()) return false;
    if (ax25[off] != 0x03) return false;            // UI only
    if (ax25[off + 1] != 0xF0) return false;        // no-L3 only
    out.info.assign(ax25.begin() + off + 2, ax25.end());
    return true;
}

} // namespace mesh25
