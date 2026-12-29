#!/usr/bin/env bash
# Build the distribution binaries with Docker and stage them in out/, named with
# their architecture suffix so the files are ready to upload as release assets:
#   out/radapter-linux-x86_64              static executable (musl, static-pie, LTO, mimalloc)
#   out/radapter-linux-aarch64
#   out/libradapter_gui-linux-x86_64.so    Qt GUI plugin (glibc DSO, loaded through solo)
#   out/libradapter_gui-linux-aarch64.so
#   out/libradapter_pq-linux-x86_64.so     libpq SQL plugin (glibc DSO, loaded through solo)
#   out/libradapter_pq-linux-aarch64.so
# The binaries are unstripped. Every plugin is built against a shared SDK
# (RADAPTER_SDK_ONLY) on the glibc platform it will run on; only the core is
# static. All arm64 builds are true cross builds on the build host (no emulation).
#
# Env: PLATFORMS="amd64 arm64", TARGETS="static gui libpq",
#      DOCKER_CACHE=gha — the GitHub Actions cache backend, one scope per
#      target/arch; it keeps the image layers and the CPM source cache of the
#      Dockerfiles (the `--mount=type=cache,target=/cpm` mounts) between runs.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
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

# deploy name of <target>'s artifact for <name> (linux-x86_64 | linux-aarch64)
deploy_name() {
    case "$1" in
        static) echo "radapter-$2" ;;
        gui) echo "libradapter_gui-$2.so" ;;
        libpq) echo "libradapter_pq-$2.so" ;;
    esac
}

# file name the image itself writes
artifact_name() {
    case "$1" in
        static) echo radapter ;;
        *) deploy_name "$1" "$2" ;;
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
        docker buildx build "$ROOT" \
            "${cache[@]}" \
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
        deploy="$(deploy_name "$target" "$name")"
        local artifact
        artifact="$(artifact_name "$target" "$name")"
        local src
        src="$(find "$STAGE/$target/$arch" -name "$artifact" -type f | head -n1)"
        if [ -z "$src" ]; then
            echo "missing build artifact $artifact ($target/$arch)" >&2
            exit 1
        fi
        cp -f "$src" "$OUT/$deploy"
    done
}

mkdir -p "$OUT"
for target in $TARGETS; do
    build "$target"
    stage "$target"
done

echo "=== done ==="
ls -la "$OUT"
