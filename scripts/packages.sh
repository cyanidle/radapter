#!/usr/bin/env bash
# Build all distribution artifacts with Docker and assemble the DEBs.
# Artifacts land under their deploy names, ready to copy:
#   out/<arch>/radapter                    fully static executable (musl, static-pie)
#   out/<arch>/libradapter_gui.so          Qt GUI plugin (glibc, via solo)
#   out/<arch>/libradapter_pq.so           libpq SQL plugin (glibc, via solo)
#   out/<arch>/libradapter_ros_jazzy.so    ROS 2 Jazzy plugin (glibc, via solo)
# with <arch> = amd64 | aarch64 ($PLATFORMS: amd64 arm64), plus one `radapter` DEB
# per architecture (out/radapter_<version>_<deb-arch>.deb) bundling the executable
# and the gui/libpq plugins under their deploy names. The ROS 2 plugin is shipped
# separately (a project of its own, pulling in the ROS runtime): it is built and
# staged, never packaged.
# Every plugin is built against a shared SDK (RADAPTER_SDK_ONLY) on the glibc
# platform it will run on; only the core is static.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out}"
VERSION="${VERSION:-3.0}"
PLATFORMS="${PLATFORMS:-amd64 arm64}"
JOBS="${BUILD_JOBS:-4}"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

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
            --build-arg "BUILD_JOBS=$JOBS" \
            -f "$ROOT/scripts/$dockerfile" \
            --output "type=local,dest=$STAGE/$subdir"
    done
}

docker_build Dockerfile.static static
docker_build Dockerfile.gui gui
docker_build Dockerfile.libpq libpq
docker_build Dockerfile.ros ros

# The static image runs scripts/static-packages.sh and already writes
# <arch>/radapter; the plugin images name their outputs -linux-<arch>.so.
# stage <artifact as a plugin image names it> <deploy name>
stage() {
    local src
    src="$(find "$STAGE" -name "$1" -type f | head -n1)"
    if [ -z "$src" ]; then
        echo "missing build artifact $1" >&2
        exit 1
    fi
    cp -f "$src" "$OUT/$ARCH_DIR/$2"
}

for arch in $PLATFORMS; do
    case "$arch" in
        arm64) DEB_ARCH=arm64; ARCH_DIR=aarch64; NAME=linux-aarch64 ;;
        amd64) DEB_ARCH=amd64; ARCH_DIR=amd64; NAME=linux-x86_64 ;;
        *) echo "Unknown platform: $arch" >&2; exit 1 ;;
    esac
    mkdir -p "$OUT/$ARCH_DIR"
    if [ ! -f "$STAGE/static/$ARCH_DIR/radapter" ]; then
        echo "missing build artifact static/$ARCH_DIR/radapter" >&2
        exit 1
    fi
    cp -f "$STAGE/static/$ARCH_DIR/radapter" "$OUT/$ARCH_DIR/radapter"
    stage "libradapter_gui-$NAME.so" libradapter_gui.so
    stage "libradapter_pq-$NAME.so" libradapter_pq.so
    stage "libradapter_ros-$NAME.so" libradapter_ros_jazzy.so
    PKG="$STAGE/pkg-$arch"
    mkdir -p "$PKG/usr/bin" "$PKG/usr/lib/radapter/plugins"
    cp "$OUT/$ARCH_DIR/radapter" "$PKG/usr/bin/radapter"
    cp "$OUT/$ARCH_DIR/libradapter_gui.so" "$OUT/$ARCH_DIR/libradapter_pq.so" \
        "$PKG/usr/lib/radapter/plugins/"
    "$ROOT/scripts/make-deb.sh" "$OUT" "$PKG" radapter "$VERSION" "$DEB_ARCH" \
        "libqt6core6t64, libqt6gui6t64, libqt6qml6, libqt6quick6, libqt6widgets6t64, qml6-module-qtqml, qml6-module-qtqml-models, qml6-module-qtcore, qml6-module-qt-labs-settings, qml6-module-qtqml-workerscript, qml6-module-qtquick, qml6-module-qtquick-controls, qml6-module-qtquick-layouts, qml6-module-qtquick-window, qml6-module-qtquick-dialogs, qml6-module-qtquick-templates, qml6-module-qtcharts, libpq5" \
        "Fully static radapter runtime with the Qt GUI and libpq SQL plugins" \
        "radapter-gui, radapter-headless, radapter-jit-gui, radapter-jit-headless, radapter-libpq" \
        "radapter-gui, radapter-headless, radapter-jit-gui, radapter-jit-headless, radapter-libpq"
done

echo "=== done ==="
ls -la "$OUT" "$OUT"/*/
