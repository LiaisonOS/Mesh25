#!/usr/bin/env bash
# Build + run the Mesh25 engine validation (pure C++, no Qt).
# Needs: g++, libssl-dev, zlib1g-dev.
set -e
cd "$(dirname "$0")/.."

ENGINE="engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
        engine/Keystore.cpp engine/Ax25.cpp engine/KissFraming.cpp"

echo "### Slice 1 — codec + Ed25519"
g++ -std=c++17 -Wall -Wextra test/codec_test.cpp $ENGINE -lssl -lcrypto -lz -o /tmp/m25_codec
/tmp/m25_codec

echo "### Slices 2+3 — Keystore + AX.25/KISS transport"
g++ -std=c++17 -Wall -Wextra test/transport_test.cpp $ENGINE -lssl -lcrypto -lz -o /tmp/m25_transport
/tmp/m25_transport
