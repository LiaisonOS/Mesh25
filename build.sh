#!/bin/bash
#
# Author  : Sylvain Deguire (VA2OPS)
# Purpose : Out-of-source build for Mesh25 (native C++/Qt mesh station).
#
set -e
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/../Mesh25-build"

MODE="prod"
QMAKE_ARGS=""
if [ "${1:-}" = "--drill" ]; then MODE="drill"; QMAKE_ARGS="CONFIG+=drill"; fi

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
qmake6 "$SCRIPT_DIR/Mesh25.pro" $QMAKE_ARGS
make -j"$(nproc)"

echo "Binary: $BUILD_DIR/Mesh25  (build: $MODE)"
if strings -a "$BUILD_DIR/Mesh25" | grep -q 'ScenarioRunner\|Shift+Ctrl+R'; then
    [ "$MODE" = "drill" ] && echo "drill facility present (DEV build - not for the ISO)"                           || { echo "!! PROD BUILD CONTAINS DRILL CODE - do not ship"; exit 1; }
else
    [ "$MODE" = "prod" ] && echo "verified: no drill code in the binary (safe to ship)"                          || echo "!! drill build has no drill code - check CONFIG"
fi
