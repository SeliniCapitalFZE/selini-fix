#!/usr/bin/env bash
# Build md (market data), oe (order entry) and dc (drop copy):
#   C++17, includes src/ + third_party, links libcrypto + pthread.
set -euo pipefail

# Resolve the directory this script lives in, so it works from anywhere.
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

CXX="${CXX:-c++}"
BUILD_TYPE="${BUILD_TYPE:-Release}"

# Optimization flags per build type (defaults to an optimized Release build).
if [ "$BUILD_TYPE" = "Debug" ]; then
  OPT="-g -O0"
else
  OPT="-O3 -DNDEBUG"
fi

mkdir -p "$DIR/build"

# Each binary is one self-contained compile of its own main (everything else is
# header-only). name:source pairs:
build_one() {
  local out="$DIR/build/$1" src="$DIR/src/$2"
  set -x
  "$CXX" \
    -std=c++17 \
    $OPT \
    -Wall -Wextra \
    -I"$DIR/src" \
    -I"$DIR/third_party/hffix" \
    -I"$DIR/third_party" \
    "$src" \
    -o "$out" \
    -lcrypto -lpthread
  set +x
  echo "Built: $out"
}

build_one md md_main.cpp
build_one oe oe_main.cpp
build_one dc dc_main.cpp
