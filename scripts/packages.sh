#!/usr/bin/env bash
# Build all distribution artifacts with Docker and assemble the DEBs:
#   radapter-linux-{x86_64,aarch64}          fully static executable (musl)
#   libradapter_gui-linux-*.so               Qt GUI plugin (glibc, via solo)
#   libradapter_pq-linux-*.so                libpq SQL plugin (glibc via solo)
#   libradapter_ros-linux-*.so               ROS 2 plugin (glibc via solo)
# and one `radapter` DEB per architecture bundling the executable and all
# plugins. Everything lands flat in ${OUT:-out/}; nothing else is kept there.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/out}"
VERSION="${VERSION:-3.0}"
PLATFORMS="${PLATFORMS:-amd64 arm64}"
JOBS="${BUILD_JOBS:-4}"

mkdir -p "$OUT"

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
docker_build Dockerfile.libpq libpq
docker_build Dockerfile.ros ros

for arch in $PLATFORMS; do
    if [ "$arch" = arm64 ]; then
        DEB_ARCH=arm64
        NAME=linux-aarch64
    else
        DEB_ARCH=amd64
        NAME=linux-x86_64
    fi
    for f in "radapter-$NAME" "libradapter_gui-$NAME.so" "libradapter_pq-$NAME.so" "libradapter_ros-$NAME.so"; do
        src="$(find "$STAGE" -name "$f" -type f | head -n1)"
        if [ -z "$src" ]; then
            echo "missing build artifact $f" >&2
            exit 1
        fi
        cp -f "$src" "$OUT/$f"
    done
    PKG="$STAGE/pkg-$arch"
    mkdir -p "$PKG/usr/bin" "$PKG/usr/lib/radapter/plugins"
    cp "$OUT/radapter-$NAME" "$PKG/usr/bin/radapter"
    cp "$OUT/libradapter_gui-$NAME.so" "$PKG/usr/lib/radapter/plugins/libradapter_gui.so"
    cp "$OUT/libradapter_pq-$NAME.so" "$PKG/usr/lib/radapter/plugins/libradapter_pq.so"
    cp "$OUT/libradapter_ros-$NAME.so" "$PKG/usr/lib/radapter/plugins/libradapter_ros.so"
    "$ROOT/scripts/make-deb.sh" "$OUT" "$PKG" radapter "$VERSION" "$DEB_ARCH" \
        "libqt6core6t64, libqt6gui6t64, libqt6qml6, libqt6quick6, libqt6widgets6t64, qml6-module-qtqml, qml6-module-qtqml-models, qml6-module-qtcore, qml6-module-qt-labs-settings, qml6-module-qtqml-workerscript, qml6-module-qtquick, qml6-module-qtquick-controls, qml6-module-qtquick-layouts, qml6-module-qtquick-window, qml6-module-qtquick-dialogs, qml6-module-qtquick-templates, qml6-module-qtcharts, libpq5, ros-jazzy-rclcpp, ros-jazzy-rosidl-typesupport-introspection-cpp" \
        "Fully static radapter runtime with the Qt GUI, libpq SQL and ROS 2 plugins" \
        "radapter-gui, radapter-headless, radapter-jit-gui, radapter-jit-headless, radapter-libpq, radapter-ros" \
        "radapter-gui, radapter-headless, radapter-jit-gui, radapter-jit-headless, radapter-libpq, radapter-ros"
done

echo "=== done ==="
ls -la "$OUT"
