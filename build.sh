#!/bin/bash
#
# Author  : Sylvain Deguire (VA2OPS)
# Purpose : Out-of-source build for Mesh25 (native C++/Qt mesh station).
#
set -e
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/../Mesh25-build"

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
qmake6 "$SCRIPT_DIR/Mesh25.pro"
make -j"$(nproc)"

echo "Binary: $BUILD_DIR/Mesh25"
