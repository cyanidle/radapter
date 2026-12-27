#!/usr/bin/env bash
# Build all distribution packages with Docker:
#   radapter       static musl executable + radapter_gui Qt plugin (via solo), DEB
#   radapter-libpq libpq SQL plugin built on Ubuntu 20.04 (glibc 2.31), DEB
#   radapter-ros   standalone ROS 2 runtime built on ros:jazzy, DEB
# for linux/amd64 and linux/arm64. Artifacts land in ${OUT:-out}/.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out}"
VERSION="${VERSION:-3.0}"
PLATFORMS="${PLATFORMS:-amd64 arm64}"
JOBS="${BUILD_JOBS:-4}"

mkdir -p "$OUT"

docker_build() {
    local dockerfile=$1
    local subdir=$2
    local plat
    for arch in $PLATFORMS; do
        plat="linux/$arch"
        echo "=== $dockerfile -> $plat ==="
        docker buildx build "$ROOT" \
            --platform "$plat" \
            --build-arg "TARGETARCH=$arch" \
            --build-arg "RADAPTER_VERSION=$VERSION" \
            --build-arg "BUILD_JOBS=$JOBS" \
            -f "$ROOT/scripts/$dockerfile" \
            --output "type=local,dest=$OUT/$subdir"
    done
}

docker_build Dockerfile.static static
docker_build Dockerfile.libpq libpq
docker_build Dockerfile.ros ros

mkdir -p "$OUT/packages" "$OUT/bin"
find "$OUT/static" "$OUT/libpq" "$OUT/ros" -name '*.deb' -exec cp -f {} "$OUT/packages/" \;
find "$OUT/static" "$OUT/libpq" "$OUT/ros" -type f ! -name '*.deb' -exec cp -f {} "$OUT/bin/" \;
echo "=== done ==="
ls -la "$OUT/packages" "$OUT/bin"
