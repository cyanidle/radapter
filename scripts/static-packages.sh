#!/usr/bin/env bash
# Build the fully static headless radapter executables:
#   linux-x86_64    musl + static libc++, native clang
#   linux-aarch64   musl + static libc++, cross-compiled with clang
#   windows-x86_64  LLVM-MinGW, statically linked C/C++ runtime
#
# Artifacts land in ${OUT:-out/static}, build trees in
# ${BUILD_ROOT:-out/static-build}. The cross builds use the host tools
# (radapter-embed) from ${HOST_BUILD:-out/static-build/host}, a host build dir
# that is configured and built on demand.
#
# Host tooling (Linux host):
#   - clang / clang++ (CLANG, CLANGXX override), lld
#   - linux-libc-dev-arm64-cross                            (aarch64)
#   - LLVM_MINGW_ROOT (default /opt/llvm-mingw)             (windows)
#
# Usage: scripts/static-packages.sh [linux-x86_64] [linux-aarch64] [windows-x86_64]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out/static}"
BUILD_ROOT="${BUILD_ROOT:-$ROOT/out/static-build}"
HOST_BUILD="${HOST_BUILD:-$BUILD_ROOT/host}"
CLANG="${CLANG:-clang}"
CLANGXX="${CLANGXX:-clang++}"
CLANG="$(command -v "$CLANG")"
CLANGXX="$(command -v "$CLANGXX")"
CPM_CACHE="${CPM_SOURCE_CACHE:-$HOME/.cache/CPM}"
JOBS="${JOBS:-$(nproc)}"
LLVM_MINGW_ROOT="${LLVM_MINGW_ROOT:-/opt/llvm-mingw}"
export LLVM_MINGW_ROOT

mkdir -p "$OUT" "$BUILD_ROOT"
EMBED_TOOL="$HOST_BUILD/bin/radapter-embed"

configure_build() {
    local dir=$1
    shift
    cmake -G Ninja -S "$ROOT" -B "$dir" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCPM_SOURCE_CACHE="$CPM_CACHE" \
        -DRADAPTER_GUI=OFF -DRADAPTER_STATIC=ON \
        "$@"
}

build_host_tools() {
    echo "=== host tools: radapter-embed -> $HOST_BUILD ==="
    configure_build "$HOST_BUILD" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_JIT=OFF -DRADAPTER_SQL_PLUGINS=sqlite -DRADAPTER_CAN_PLUGINS=
    cmake --build "$HOST_BUILD" --target radapter-embed -j"$JOBS"
}

build_linux_x86_64() {
    echo "=== linux-x86_64 (musl static) ==="
    local dir="$BUILD_ROOT/linux-x86_64"
    configure_build "$dir" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
        -DRADAPTER_MUSL=ON -DRADAPTER_STATIC_LIBCXX=ON \
        -DRADAPTER_PLUGINS_WITH_SOLO=ON \
        -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
        -DRADAPTER_SQL_PLUGINS=sqlite
    cmake --build "$dir" --target radapter -j"$JOBS"
    cp "$dir/bin/radapter" "$OUT/radapter-linux-x86_64"
}

build_linux_aarch64() {
    echo "=== linux-aarch64 (musl static, cross) ==="
    local dir="$BUILD_ROOT/linux-aarch64"
    local extra=()
    if [ -n "${RADAPTER_MUSL_UAPI_DIR:-}" ]; then
        extra+=("-DRADAPTER_MUSL_UAPI_DIR=$RADAPTER_MUSL_UAPI_DIR")
    fi
    configure_build "$dir" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/scripts/cmake/toolchain_musl_aarch64.cmake" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
        -DRADAPTER_MUSL=ON -DRADAPTER_STATIC_LIBCXX=ON \
        -DRADAPTER_PLUGINS_WITH_SOLO=ON \
        -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
        -DRADAPTER_SQL_PLUGINS=sqlite \
        -DRADAPTER_EMBED_TOOL="$EMBED_TOOL" \
        "${extra[@]}"
    cmake --build "$dir" --target radapter -j"$JOBS"
    cp "$dir/bin/radapter" "$OUT/radapter-linux-aarch64"
}

build_windows_x86_64() {
    echo "=== windows-x86_64 (LLVM-MinGW static) ==="
    local dir="$BUILD_ROOT/windows-x86_64"
    configure_build "$dir" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/scripts/cmake/toolchain_mingw_x86_64.cmake" \
        -DRADAPTER_JIT=OFF \
        -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
        -DRADAPTER_SQL_PLUGINS=sqlite \
        -DRADAPTER_EMBED_TOOL="$EMBED_TOOL"
    cmake --build "$dir" --target radapter -j"$JOBS"
    cp "$dir/bin/radapter.exe" "$OUT/radapter-windows-x86_64.exe"
}

TARGETS=("$@")
if [ ${#TARGETS[@]} -eq 0 ]; then
    TARGETS=(linux-x86_64 linux-aarch64 windows-x86_64)
fi

need_host=0
for t in "${TARGETS[@]}"; do
    case "$t" in
        linux-x86_64) ;;
        linux-aarch64|windows-x86_64) need_host=1 ;;
        *) echo "Unknown target: $t" >&2; exit 1 ;;
    esac
done

if [ "$need_host" = 1 ]; then
    build_host_tools
fi

for t in "${TARGETS[@]}"; do
    case "$t" in
        linux-x86_64) build_linux_x86_64 ;;
        linux-aarch64) build_linux_aarch64 ;;
        windows-x86_64) build_windows_x86_64 ;;
    esac
done

echo "=== done: $OUT ==="
ls -la "$OUT"
