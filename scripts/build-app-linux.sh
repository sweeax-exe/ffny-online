#!/bin/bash
# Build the Linux setup's window (src/app_linux) with the setup payload's own compiler and SDL3, so it
# starts wherever the game does (glibc 2.31).
#   build-app-linux.sh <unpacked payload> <build folder>     -> <build folder>/ffny-setup
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PAYLOAD="$(cd "$1" && pwd)"
OUT="$2"
TOOLS="$PAYLOAD/tools/bin"
IMGUI=$(echo "$PAYLOAD"/source/setup-deps/imgui/imgui-*)
export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$OUT/zig-cache}" ZIG_LOCAL_CACHE_DIR="${ZIG_LOCAL_CACHE_DIR:-$OUT/zig-cache}"
rm -rf "$OUT/cmake"
mkdir -p "$OUT"
"$TOOLS/cmake" -S "$ROOT/src/app_linux" -B "$OUT/cmake" -G Ninja -DCMAKE_MAKE_PROGRAM="$TOOLS/ninja" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$TOOLS/zig-cc" -DCMAKE_CXX_COMPILER="$TOOLS/zig-c++" \
    -DCMAKE_AR="$TOOLS/zig-ar" -DCMAKE_RANLIB="$TOOLS/zig-ranlib" -DCMAKE_EXE_LINKER_FLAGS=-s \
    -DCMAKE_PREFIX_PATH="$PAYLOAD/deps" -DIMGUI_DIR="$IMGUI"
"$TOOLS/cmake" --build "$OUT/cmake" -j "${DEFJAM_BUILD_JOBS:-$(nproc)}"
cp "$OUT/cmake/ffny-setup" "$OUT/ffny-setup"
