//
// Mesh25 — Compression.cpp
//
#include "Compression.h"
#include <zlib.h>
#include <stdexcept>

namespace mesh25 {

std::vector<uint8_t> deflateRaw(const std::string &data)
{
    z_stream s{};
    // windowBits -15 = raw deflate (no header/trailer).
    if (deflateInit2(&s, Z_BEST_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw std::runtime_error("Compression: deflateInit2 failed");

    s.next_in  = (Bytef *)data.data();
    s.avail_in = (uInt)data.size();

    std::vector<uint8_t> out;
    unsigned char buf[4096];
    int ret;
    do {
        s.next_out  = buf;
        s.avail_out = sizeof(buf);
        ret = deflate(&s, Z_FINISH);
        out.insert(out.end(), buf, buf + (sizeof(buf) - s.avail_out));
    } while (ret == Z_OK);
    deflateEnd(&s);
    if (ret != Z_STREAM_END) throw std::runtime_error("Compression: deflate failed");
    return out;
}

std::string inflateRaw(const std::vector<uint8_t> &data)
{
    z_stream s{};
    if (inflateInit2(&s, -15) != Z_OK)
        throw std::runtime_error("Compression: inflateInit2 failed");

    s.next_in  = (Bytef *)data.data();
    s.avail_in = (uInt)data.size();

    std::string out;
    char buf[4096];
    int ret;
    do {
        s.next_out  = (Bytef *)buf;
        s.avail_out = sizeof(buf);
        ret = inflate(&s, Z_NO_FLUSH);
        if (ret == Z_DATA_ERROR || ret == Z_MEM_ERROR || ret == Z_NEED_DICT) {
            inflateEnd(&s);
            throw std::runtime_error("Compression: inflate failed (corrupt input)");
        }
        out.append(buf, sizeof(buf) - s.avail_out);
    } while (ret != Z_STREAM_END);
    inflateEnd(&s);
    return out;
}

} // namespace mesh25
