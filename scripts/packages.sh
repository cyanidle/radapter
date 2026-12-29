#!/usr/bin/env bash
# Build the distribution binaries with Docker and stage them in out/, named with
# their architecture suffix so the files are ready to upload as release assets:
#   out/radapter-linux-x86_64             static executable (musl, static-pie, LTO, mimalloc)
#   out/radapter-linux-aarch64
#   out/libradapter_gui-linux-x86_64.so   Qt GUI plugin (glibc DSO, loaded through solo)
#   out/libradapter_gui-linux-aarch64.so
#   out/libradapter_pq-linux-x86_64.so    libpq SQL plugin (glibc DSO, loaded through solo)
#   out/libradapter_pq-linux-aarch64.so
# The binaries are unstripped. Every plugin is built against a shared SDK
# (RADAPTER_SDK_ONLY) on the glibc platform it will run on; only the core is
# static. All arm64 builds are true cross builds on the build host (no emulation).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out}"
PLATFORMS="${PLATFORMS:-amd64 arm64}"
JOBS="${BUILD_JOBS:-4}"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

docker_build() {
    local dockerfile=$1
    local arch
    for arch in $PLATFORMS; do
        echo "=== $dockerfile -> linux/$arch ==="
        docker buildx build "$ROOT" \
            --platform "linux/$arch" \
            --build-arg "TARGETARCH=$arch" \
            --build-arg "BUILD_JOBS=$JOBS" \
            -f "$ROOT/scripts/$dockerfile" \
            --output "type=local,dest=$STAGE/$dockerfile/$arch"
    done
}

docker_build Dockerfile.static
docker_build Dockerfile.gui
docker_build Dockerfile.libpq

# stage <image> <artifact name the image writes> <deploy name>
stage() {
    local src
    src="$(find "$STAGE/$1" -name "$2" -type f | head -n1)"
    if [ -z "$src" ]; then
        echo "missing build artifact $2 ($1)" >&2
        exit 1
    fi
    cp -f "$src" "$OUT/$3"
}

mkdir -p "$OUT"
for arch in $PLATFORMS; do
    case "$arch" in
        arm64) NAME=linux-aarch64 ;;
        amd64) NAME=linux-x86_64 ;;
        *) echo "Unknown platform: $arch" >&2; exit 1 ;;
    esac
    stage Dockerfile.static radapter "radapter-$NAME"
    stage Dockerfile.gui "libradapter_gui-$NAME.so" "libradapter_gui-$NAME.so"
    stage Dockerfile.libpq "libradapter_pq-$NAME.so" "libradapter_pq-$NAME.so"
done

echo "=== done ==="
ls -la "$OUT"
