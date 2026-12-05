#!/usr/bin/env bash
# Build + run the remote-head protocol test (Qt, localhost, no radios).
# Needs: g++, Qt6 Core/Network dev, and the static QtWebSockets build in
# ~/LiaisonOS/libs/qtwebsockets (same one Mesh25.pro links).
set -e
cd "$(dirname "$0")/.."

QTF="$(pkg-config --cflags Qt6Core Qt6Network)"
QTL="$(pkg-config --libs   Qt6Core Qt6Network)"
MOC=/usr/lib/qt6/libexec/moc; [ -x "$MOC" ] || MOC=$(command -v moc)

WSROOT=/home/va2ops/LiaisonOS/libs/qtwebsockets/build
WSINC="-I$WSROOT/include -I$WSROOT/include/QtWebSockets"
WSLIB="$WSROOT/lib/x86_64-linux-gnu/libQt6WebSockets.a"

OUT=/tmp/m25remote; mkdir -p "$OUT"
"$MOC" $WSINC app/RemoteHead.h -o "$OUT/moc_RemoteHead.cpp"

g++ -std=c++17 -Wall -fPIC $QTF $WSINC -Iapp \
    test/remotehead_test.cpp app/RemoteHead.cpp "$OUT/moc_RemoteHead.cpp" \
    "$WSLIB" $QTL -o "$OUT/remote"

"$OUT/remote"
