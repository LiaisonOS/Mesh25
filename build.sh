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
NOBEACONS=0
for a in "$@"; do
    case "$a" in
        --drill)     MODE="drill"; QMAKE_ARGS="CONFIG+=drill" ;;
        --nobeacons) NOBEACONS=1 ;;
        *) echo "unknown option: $a  (use --drill, --drill --nobeacons)"; exit 1 ;;
    esac
done
if [ "$NOBEACONS" = 1 ]; then
    [ "$MODE" = "drill" ] || { echo "--nobeacons is for drill builds only: ./build.sh --drill --nobeacons"; exit 1; }
    MODE="drill-nobeacons"; QMAKE_ARGS="CONFIG+=drill CONFIG+=nobeacons"
fi

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
STAMP="$BUILD_DIR/.build-mode"
if [ ! -f "$STAMP" ] || [ "$(cat "$STAMP")" != "$MODE" ]; then
    echo "build type is $MODE (was: $(cat "$STAMP" 2>/dev/null || echo unknown)) - full rebuild"
    [ -f Makefile ] && make clean >/dev/null 2>&1 || true
    rm -f Mesh25
fi
qmake6 "$SCRIPT_DIR/Mesh25.pro" $QMAKE_ARGS
make -j"$(nproc)"
echo "$MODE" > "$STAMP"

echo "Binary: $BUILD_DIR/Mesh25  (build: $MODE)"
[ "$MODE" = "drill-nobeacons" ] && echo "automatic beacons OFF in this build (Ctrl+B / scenario cues only)"
if strings -a "$BUILD_DIR/Mesh25" | grep -q 'ScenarioRunner\|Shift+Ctrl+R'; then
    [ "${MODE#drill}" != "$MODE" ] && echo "drill facility present (DEV build - not for the ISO)"                           || { echo "!! PROD BUILD CONTAINS DRILL CODE - do not ship"; exit 1; }
else
    [ "$MODE" = "prod" ] && echo "verified: no drill code in the binary (safe to ship)"                          || echo "!! drill build has no drill code - check CONFIG"
fi
