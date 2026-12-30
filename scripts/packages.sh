#!/usr/bin/env bash
# The distribution binaries: the Docker builds (release assets) and the native
# fully static musl executables.
#
# Docker build — TARGETS="static gui libpq", PLATFORMS="amd64 arm64":
#   scripts/packages.sh
#   out/radapter-linux-x86_64              static executable (musl, static-pie, mimalloc)
#   out/radapter-linux-aarch64
#   out/libradapter_qt6-linux-x86_64.so    Qt GUI plugins (glibc DSOs, loaded through solo)
#   out/libradapter_qt6-linux-aarch64.so
#   out/libradapter_qt5-linux-x86_64.so
#   out/libradapter_qt5-linux-aarch64.so
#   out/libradapter_pq-linux-x86_64.so     libpq SQL plugin (glibc DSO, loaded through solo)
#   out/libradapter_pq-linux-aarch64.so
# Unstripped. Every plugin is built against a shared SDK (RADAPTER_SDK_ONLY) on
# the glibc platform it will run on; only the core is static. All arm64 builds
# are true cross builds on the build host (no emulation). DOCKER_CACHE=gha
# selects the GitHub Actions cache backend, one scope per target/arch; it keeps
# the image layers and the CPM source cache of the Dockerfiles (the
# `--mount=type=cache,target=/cpm` mounts) between workflow runs.
#
# Native static build — used inside Dockerfile.static and for local builds:
#   scripts/packages.sh static-native [linux-x86_64] [linux-aarch64]
# Builds the fully static executables (musl + Alpine static libstdc++,
# mimalloc, static-pie, unstripped) into ${OUT:-out}/<amd64|aarch64>/radapter;
# build trees in ${BUILD_ROOT:-out/static-build}; the aarch64 cross build takes
# the host tools (radapter-embed) from ${HOST_BUILD:-$BUILD_ROOT/host}, built on
# demand. Configure points at the Alpine rootfs with RADAPTER_ALPINE_SYSROOT
# (scripts/alpine-sysroot.sh creates one). Host tooling: clang/clang++
# (CLANG, CLANGXX override), lld, python3, linux-libc-dev-arm64-cross (aarch64).
# Extra CMake arguments can be passed in EXTRA_CMAKE_ARGS.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

native_static() {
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
    local embed_tool="$HOST_BUILD/bin/radapter-embed"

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
        "$ROOT/scripts/host-embed-tool.sh" "$HOST_BUILD" \
            -DCMAKE_C_COMPILER="$CLANG" -DCMAKE_CXX_COMPILER="$CLANGXX"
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
            -DRADAPTER_EMBED_TOOL="$embed_tool" \
            "${extra[@]}" "${EXTRA_CMAKE_ARGS[@]}"
        cmake --build "$dir" --target radapter -j"$JOBS"
        mkdir -p "$OUT/aarch64"
        cp "$dir/bin/radapter" "$OUT/aarch64/radapter"
    }

    local targets=("$@")
    if [ ${#targets[@]} -eq 0 ]; then
        targets=(linux-x86_64 linux-aarch64)
    fi

    local need_host=0
    local t
    for t in "${targets[@]}"; do
        case "$t" in
            linux-x86_64) ;;
            linux-aarch64) need_host=1 ;;
            *) echo "Unknown target: $t" >&2; exit 1 ;;
        esac
    done

    if [ "$need_host" = 1 ]; then
        build_host_tools
    fi

    for t in "${targets[@]}"; do
        case "$t" in
            linux-x86_64) build_linux_x86_64 ;;
            linux-aarch64) build_linux_aarch64 ;;
        esac
    done

    echo "=== done: $OUT ==="
    ls -la "$OUT"
}

if [ "${1:-}" = "static-native" ]; then
    shift
    native_static "$@"
    exit 0
fi

OUT="${OUT:-$ROOT/out}"
PLATFORMS="${PLATFORMS:-amd64 arm64}"
TARGETS="${TARGETS:-static gui libpq}"
JOBS="${BUILD_JOBS:-4}"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

dockerfile_of() {
    case "$1" in
        static) echo Dockerfile.static ;;
        gui) echo Dockerfile.gui ;;
        libpq) echo Dockerfile.libpq ;;
        *) echo "Unknown target: $1" >&2; exit 1 ;;
    esac
}

# deploy names of <target>'s artifacts for <name> (linux-x86_64 | linux-aarch64)
deploy_names() {
    case "$1" in
        static) echo "radapter-$2" ;;
        gui) echo "libradapter_qt6-$2.so libradapter_qt5-$2.so" ;;
        libpq) echo "libradapter_pq-$2.so" ;;
    esac
}

# file name the image itself writes for a deploy name
artifact_name() {
    case "$1" in
        static) echo radapter ;;
        *) echo "$2" ;;
    esac
}

linux_name() {
    case "$1" in
        amd64) echo linux-x86_64 ;;
        arm64) echo linux-aarch64 ;;
        *) echo "Unknown platform: $1" >&2; exit 1 ;;
    esac
}

build() {
    local target=$1
    local dockerfile
    dockerfile="$(dockerfile_of "$target")"
    local arch
    for arch in $PLATFORMS; do
        echo "=== $dockerfile -> linux/$arch ==="
        local cache=()
        if [ "${DOCKER_CACHE:-}" = "gha" ]; then
            cache=(--cache-from "type=gha,scope=radapter-$target-$arch"
                --cache-to "type=gha,mode=max,scope=radapter-$target-$arch")
        fi
        # APT_MIRROR / APT_PORTS_MIRROR override the Ubuntu archives the images
        # install from (e.g. a local mirror); the defaults are the official
        # ones so CI needs no settings
        local mirror=()
        if [ -n "${APT_MIRROR:-}" ]; then
            mirror+=(--build-arg "APT_MIRROR=$APT_MIRROR")
        fi
        if [ -n "${APT_PORTS_MIRROR:-}" ]; then
            mirror+=(--build-arg "APT_PORTS_MIRROR=$APT_PORTS_MIRROR")
        fi
        docker buildx build "$ROOT" \
            "${cache[@]}" "${mirror[@]}" \
            --platform "linux/$arch" \
            --build-arg "TARGETARCH=$arch" \
            --build-arg "BUILD_JOBS=$JOBS" \
            -f "$ROOT/scripts/$dockerfile" \
            --output "type=local,dest=$STAGE/$target/$arch"
    done
}

stage() {
    local target=$1
    local arch
    for arch in $PLATFORMS; do
        local name
        name="$(linux_name "$arch")"
        local deploy
        for deploy in $(deploy_names "$target" "$name"); do
            local artifact
            artifact="$(artifact_name "$target" "$deploy")"
            local src
            src="$(find "$STAGE/$target/$arch" -name "$artifact" -type f | head -n1)"
            if [ -z "$src" ]; then
                echo "missing build artifact $artifact ($target/$arch)" >&2
                exit 1
            fi
            cp -f "$src" "$OUT/$deploy"
        done
    done
}

mkdir -p "$OUT"
for target in $TARGETS; do
    build "$target"
    stage "$target"
done

echo "=== done ==="
ls -la "$OUT"
