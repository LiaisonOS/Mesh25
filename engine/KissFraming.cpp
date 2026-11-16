//
// Mesh25 — KissFraming.cpp
//
#include "KissFraming.h"

namespace mesh25 {

static constexpr uint8_t FEND  = 0xC0;
static constexpr uint8_t FESC  = 0xDB;
static constexpr uint8_t TFEND = 0xDC;
static constexpr uint8_t TFESC = 0xDD;

std::vector<uint8_t> kissWrap(const std::vector<uint8_t> &ax25)
{
    std::vector<uint8_t> out;
    out.reserve(ax25.size() + 8);
    out.push_back(FEND);
    out.push_back(0x00);                 // command 0x00 = data, port 0
    for (uint8_t b : ax25) {
        if (b == FEND)      { out.push_back(FESC); out.push_back(TFEND); }
        else if (b == FESC) { out.push_back(FESC); out.push_back(TFESC); }
        else                  out.push_back(b);
    }
    out.push_back(FEND);
    return out;
}

void KissDecoder::complete(std::vector<std::vector<uint8_t>> &frames)
{
    // m_buf = one raw KISS frame: [command byte][AX.25 ...]. Emit AX.25 only
    // for data frames (low nibble 0x0); ignore TNC command frames.
    if (m_buf.size() >= 2 && (m_buf[0] & 0x0F) == 0x00)
        frames.emplace_back(m_buf.begin() + 1, m_buf.end());
    m_buf.clear();
}

void KissDecoder::feed(const uint8_t *data, size_t n, std::vector<std::vector<uint8_t>> &frames)
{
    for (size_t i = 0; i < n; ++i) {
        const uint8_t b = data[i];
        if (!m_inFrame) {
            if (b == FEND) { m_inFrame = true; m_buf.clear(); m_escaped = false; }
            continue;                          // drop inter-frame noise
        }
        if (b == FEND) {                       // frame boundary (end, and maybe next start)
            if (!m_buf.empty()) complete(frames);
            m_escaped = false;                 // stay in-frame, ready for the next
            continue;
        }
        if (m_escaped) {
            m_buf.push_back(b == TFEND ? FEND : b == TFESC ? FESC : b);
            m_escaped = false;
        } else if (b == FESC) {
            m_escaped = true;
        } else {
            m_buf.push_back(b);
        }
    }
}

} // namespace mesh25
