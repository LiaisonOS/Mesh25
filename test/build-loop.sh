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
"$MOC" engine/ScenarioRunner.h -o "$OUT/moc_ScenarioRunner.cpp"

g++ -std=c++17 -Wall $QTF -Iengine -DMESH25_SRC="\"$PWD\"" \
    test/engine_loop_test.cpp \
    engine/MeshEngine.cpp engine/KissTnc.cpp engine/Keystore.cpp \
    engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
    engine/Ax25.cpp engine/KissFraming.cpp engine/ScenarioRunner.cpp \
    "$OUT/moc_MeshEngine.cpp" "$OUT/moc_KissTnc.cpp" "$OUT/moc_ScenarioRunner.cpp" \
    $QTL -lssl -lcrypto -lz -o "$OUT/loop"

# Drill build of the harness, for the drill-only modes (deaf list).
g++ -std=c++17 -Wall $QTF -Iengine -DMESH25_DRILL -DMESH25_SRC="\"$PWD\"" \
    test/engine_loop_test.cpp \
    engine/MeshEngine.cpp engine/KissTnc.cpp engine/Keystore.cpp \
    engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
    engine/Ax25.cpp engine/KissFraming.cpp engine/ScenarioRunner.cpp \
    "$OUT/moc_MeshEngine.cpp" "$OUT/moc_KissTnc.cpp" "$OUT/moc_ScenarioRunner.cpp" \
    $QTL -lssl -lcrypto -lz -o "$OUT/loop-drill"

rc=0
for mode in ${DRILL_MODES:-deaf}; do
    "$OUT/loop-drill" "$mode" || rc=1
done
for mode in ${MODES:-mail via routes trace tracelost range kissdrop qrtquiet beaconearly keymesh keymesh2 pathfinder2 roomrelay roomnorelay roomrelay2 relayorder relayorder2 dmack dmretry dmackdup dmfail dmrelay dmhoplost routehealth chat park push selfpark keyx keyall keyrelay ssid gap gap3p qrt dmgap shared busy sma sma3p pace pacenorm lbt multi bundle bundlegap starve maxframe mailscn sharedlost lost}; do
    "$OUT/loop" "$mode" || rc=1
done
exit $rc
