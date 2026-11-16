//
// Mesh25 — Packet.cpp
//
#include "Packet.h"
#include "Compression.h"
#include <stdexcept>

namespace mesh25 {

std::vector<uint8_t> Packet::assemble() const
{
    const bool doSign = !signature.empty();
    if (doSign && signature.size() > 255)
        throw std::runtime_error("Packet: signature larger than 255 bytes");

    // Compress only if it actually shrinks the message.
    std::vector<uint8_t> comp = deflateRaw(message);
    const bool doComp = comp.size() < message.size();

    uint8_t flags = 0;
    if (doComp) flags |= kFlagCompressed;
    if (doSign) flags |= kFlagSigned;

    std::vector<uint8_t> out;
    out.reserve(4 + (doSign ? 1 + signature.size() : 0) +
                (doComp ? comp.size() : message.size()));
    out.push_back(kMagic0);
    out.push_back(kMagic1);
    out.push_back(kVersion);
    out.push_back(flags);
    if (doSign) {
        out.push_back((uint8_t)signature.size());
        out.insert(out.end(), signature.begin(), signature.end());
    }
    if (doComp) out.insert(out.end(), comp.begin(), comp.end());
    else        out.insert(out.end(), message.begin(), message.end());
    return out;
}

Packet Packet::disassemble(const std::vector<uint8_t> &d)
{
    Packet p;
    if (d.size() < 4)                       throw std::runtime_error("Packet: too short");
    if (d[0] != kMagic0 || d[1] != kMagic1) throw std::runtime_error("Packet: bad magic");
    if (d[2] != kVersion)                   throw std::runtime_error("Packet: unknown version");

    const uint8_t flags = d[3];
    p.compressed = (flags & kFlagCompressed) != 0;
    p.isSigned   = (flags & kFlagSigned) != 0;

    size_t i = 4;
    if (p.isSigned) {
        if (d.size() < 5) throw std::runtime_error("Packet: missing signature length");
        const uint8_t slen = d[4];
        i = 5;
        if (d.size() < i + slen) throw std::runtime_error("Packet: truncated signature");
        p.signature.assign(d.begin() + i, d.begin() + i + slen);
        i += slen;
    }

    std::vector<uint8_t> payload(d.begin() + i, d.end());
    if (p.compressed) p.message = inflateRaw(payload);
    else              p.message = std::string(payload.begin(), payload.end());
    return p;
}

} // namespace mesh25
