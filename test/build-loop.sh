#!/usr/bin/env bash
# Build + run the Mesh25 engine loopback harness (Qt, no radios).
# Needs: g++, Qt6 (Core/Network/SerialPort) dev, libssl-dev, zlib1g-dev.
set -e
cd "$(dirname "$0")/.."

QTF="$(pkg-config --cflags Qt6Core Qt6Network Qt6SerialPort)"
QTL="$(pkg-config --libs   Qt6Core Qt6Network Qt6SerialPort)"
MOC=/usr/lib/qt6/libexec/moc; [ -x "$MOC" ] || MOC=$(command -v moc)

OUT=/tmp/m25loop; mkdir -p "$OUT"
"$MOC" engine/MeshEngine.h -o "$OUT/moc_MeshEngine.cpp"
"$MOC" engine/KissTnc.h    -o "$OUT/moc_KissTnc.cpp"

g++ -std=c++17 -Wall $QTF -Iengine \
    test/engine_loop_test.cpp \
    engine/MeshEngine.cpp engine/KissTnc.cpp engine/Keystore.cpp \
    engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
    engine/Ax25.cpp engine/KissFraming.cpp \
    "$OUT/moc_MeshEngine.cpp" "$OUT/moc_KissTnc.cpp" \
    $QTL -lssl -lcrypto -lz -o "$OUT/loop"

rc=0
for mode in mail via chat park push selfpark keyx keyall keyrelay ssid; do
    "$OUT/loop" "$mode" || rc=1
done
exit $rc
