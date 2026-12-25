#!/bin/bash
# Build KStars with the clazy static analyzer, in a separate build folder.
#
# clazy must be on PATH. It compiles with the clang++ it was built against; set CLANGXX to use another one.
# Environment:
#   CLAZY_BUILD_DIR  build folder (default: clazy_build in the current folder; it is deleted first)
#   CLANG            C compiler (default: clang)
#   CLAZY_CHECKS     the checks to run (default: the set below)
#   JOBS             parallel jobs (default: the number of processors)
set -e

SOURCE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${CLAZY_BUILD_DIR:-clazy_build}"

if ! command -v clazy > /dev/null; then
    echo "clazy was not found on PATH" >&2
    exit 1
fi

export CLAZY_CHECKS="${CLAZY_CHECKS:-level0,level1,no-non-pod-global-static,no-container-anti-pattern,no-qproperty-without-notify,no-connect-3arg-lambda}"

rm -rf "$BUILD_DIR"
cmake -S "$SOURCE_DIR" -B "$BUILD_DIR" -DCMAKE_C_COMPILER="${CLANG:-clang}" -DCMAKE_CXX_COMPILER=clazy \
    -DCCACHE_SUPPORT=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build "$BUILD_DIR" --parallel "${JOBS:-$(nproc)}"
