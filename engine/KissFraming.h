//
// Mesh25 — KissFraming.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: KISS TNC framing. TX wraps an AX.25 frame; RX is a STATEFUL decoder
//          that reassembles frames split across serial/TCP read chunks (the USB
//          KISS bug) and handles multiple frames per chunk + byte stuffing.
//
#pragma once
#include <vector>
#include <cstdint>
#include <cstddef>

namespace mesh25 {

// Wrap an AX.25 frame as a KISS data frame (command 0x00, port 0), byte-stuffed.
std::vector<uint8_t> kissWrap(const std::vector<uint8_t> &ax25);

// Feed arbitrary byte chunks; emit each complete AX.25 frame (unescaped, KISS
// command byte stripped). Robust to frames spanning multiple feed() calls.
class KissDecoder {
public:
    void feed(const uint8_t *data, size_t n, std::vector<std::vector<uint8_t>> &frames);
    void feed(const std::vector<uint8_t> &data, std::vector<std::vector<uint8_t>> &frames)
    { feed(data.data(), data.size(), frames); }
    void reset() { m_buf.clear(); m_inFrame = false; m_escaped = false; }

private:
    void complete(std::vector<std::vector<uint8_t>> &frames);

    std::vector<uint8_t> m_buf;         // current frame bytes (already unescaped)
    bool m_inFrame = false;
    bool m_escaped = false;
};

} // namespace mesh25
