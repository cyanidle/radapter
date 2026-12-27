#!/usr/bin/env bash
# Assemble a small Debian package from a prepared root directory.
#
# Usage: scripts/make-deb.sh <out-dir> <root-dir> <name> <version> <arch> <depends> <description> [conflicts] [replaces]
set -euo pipefail

OUT=$1
ROOT=$2
NAME=$3
VERSION=$4
ARCH=$5
DEPENDS=$6
DESCRIPTION=$7
CONFLICTS=${8:-}
REPLACES=${9:-}

mkdir -p "$OUT" "$ROOT/DEBIAN"
cat > "$ROOT/DEBIAN/control" <<EOF
Package: $NAME
Version: $VERSION
Architecture: $ARCH
Maintainer: Alexey Doronin <lyosha.doronin@gmail.com>
Section: utils
Priority: optional
Depends: $DEPENDS
EOF
if [ -n "$CONFLICTS" ]; then
    echo "Conflicts: $CONFLICTS" >> "$ROOT/DEBIAN/control"
fi
if [ -n "$REPLACES" ]; then
    echo "Replaces: $REPLACES" >> "$ROOT/DEBIAN/control"
fi
cat >> "$ROOT/DEBIAN/control" <<EOF
Description: $DESCRIPTION
EOF
dpkg-deb --root-owner-group --build "$ROOT" "$OUT/${NAME}_${VERSION}_${ARCH}.deb"
