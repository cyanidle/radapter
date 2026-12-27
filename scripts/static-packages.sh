#!/usr/bin/env bash
# Build the fully static radapter executables (static-pie: no interpreter, no
# shared libraries, a dynamic section that carries the SDK API for plugins):
#   linux-x86_64    musl + Alpine static libstdc++, native clang
#   linux-aarch64   musl + Alpine static libstdc++, cross-compiled with clang
#
# The core builds no plugins: they are ordinary glibc DSOs built separately
# against a shared SDK (RADAPTER_SDK_ONLY, see the Docker packaging scripts)
# and loaded at runtime through solo. Configure points at the Alpine rootfs
# with RADAPTER_ALPINE_SYSROOT.
#
# Artifacts land under their deploy names, ${OUT:-out}/<arch>/radapter with
# <arch> = amd64 | aarch64 (the same layout scripts/packages.sh fills with the
# plugins); build trees in ${BUILD_ROOT:-out/static-build}. The cross builds use
# the host tools (radapter-embed) from ${HOST_BUILD:-out/static-build/host}, a
# host build dir that is configured and built on demand.
#
# Host tooling (Linux host):
#   - clang / clang++ (CLANG, CLANGXX override), lld, python3
#   - linux-libc-dev-arm64-cross                            (aarch64)
#
# Extra CMake arguments can be passed in EXTRA_CMAKE_ARGS.
#
# Usage: scripts/static-packages.sh [linux-x86_64] [linux-aarch64]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out}"
BUILD_ROOT="${BUILD_ROOT:-$ROOT/out/static-build}"
HOST_BUILD="${HOST_BUILD:-$BUILD_ROOT/host}"
CLANG="${CLANG:-clang}"
CLANGXX="${CLANGXX:-clang++}"
CLANG="$(command -v "$CLANG")"
CLANGXX="$(command -v "$CLANGXX")"
CPM_CACHE="${CPM_SOURCE_CACHE:-$HOME/.cache/CPM}"
JOBS="${JOBS:-$(nproc)}"
read -r -a EXTRA_CMAKE_ARGS <<< "${EXTRA_CMAKE_ARGS:-}"

mkdir -p "$OUT" "$BUILD_ROOT"
EMBED_TOOL="$HOST_BUILD/bin/radapter-embed"

configure_build() {
    local dir=$1
    shift
    cmake -G Ninja -S "$ROOT" -B "$dir" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCPM_SOURCE_CACHE="$CPM_CACHE" \
        -DRADAPTER_STATIC=ON \
        "$@"
}

build_host_tools() {
    echo "=== host tools: radapter-embed -> $HOST_BUILD ==="
    configure_build "$HOST_BUILD" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_GUI=OFF \
        -DRADAPTER_JIT=OFF -DRADAPTER_SQL_PLUGINS=sqlite -DRADAPTER_CAN_PLUGINS=
    cmake --build "$HOST_BUILD" --target radapter-embed -j"$JOBS"
}

build_linux_x86_64() {
    echo "=== linux-x86_64 (musl static) ==="
    local dir="$BUILD_ROOT/linux-x86_64"
    configure_build "$dir" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
        -DRADAPTER_MUSL=ON \
        -DRADAPTER_MIMALLOC=ON \
        -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
        -DRADAPTER_SQL_PLUGINS=sqlite \
        "${EXTRA_CMAKE_ARGS[@]}"
    cmake --build "$dir" --target radapter -j"$JOBS"
    mkdir -p "$OUT/amd64"
    cp "$dir/bin/radapter" "$OUT/amd64/radapter"
}

build_linux_aarch64() {
    echo "=== linux-aarch64 (musl static, cross) ==="
    local dir="$BUILD_ROOT/linux-aarch64"
    local extra=()
    if [ -n "${RADAPTER_MUSL_UAPI_DIR:-}" ]; then
        extra+=("-DRADAPTER_MUSL_UAPI_DIR=$RADAPTER_MUSL_UAPI_DIR")
    fi
    configure_build "$dir" \
        -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchain/musl_aarch64.cmake" \
        -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX" \
        -DRADAPTER_JIT=ON -DRADAPTER_JIT_STATIC=ON \
        -DRADAPTER_MUSL=ON \
        -DRADAPTER_MIMALLOC=ON \
        -DRADAPTER_PREFER_SYSTEM_LIBS=OFF \
        -DRADAPTER_SQL_PLUGINS=sqlite \
        -DRADAPTER_EMBED_TOOL="$EMBED_TOOL" \
        "${extra[@]}" "${EXTRA_CMAKE_ARGS[@]}"
    cmake --build "$dir" --target radapter -j"$JOBS"
    mkdir -p "$OUT/aarch64"
    cp "$dir/bin/radapter" "$OUT/aarch64/radapter"
}

TARGETS=("$@")
if [ ${#TARGETS[@]} -eq 0 ]; then
    TARGETS=(linux-x86_64 linux-aarch64)
fi

need_host=0
for t in "${TARGETS[@]}"; do
    case "$t" in
        linux-x86_64) ;;
        linux-aarch64) need_host=1 ;;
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
    esac
done

echo "=== done: $OUT ==="
ls -la "$OUT"
