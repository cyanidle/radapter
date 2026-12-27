#!/usr/bin/env bash
# Assemble a small Debian package from a prepared root directory.
#
# Usage: scripts/make-deb.sh <out-dir> <root-dir> <name> <version> <arch> <depends> <description>
set -euo pipefail

OUT=$1
ROOT=$2
NAME=$3
VERSION=$4
ARCH=$5
DEPENDS=$6
DESCRIPTION=$7

mkdir -p "$OUT" "$ROOT/DEBIAN"
cat > "$ROOT/DEBIAN/control" <<EOF
Package: $NAME
Version: $VERSION
Architecture: $ARCH
Maintainer: Alexey Doronin <lyosha.doronin@gmail.com>
Section: utils
Priority: optional
Depends: $DEPENDS
Description: $DESCRIPTION
EOF
dpkg-deb --root-owner-group --build "$ROOT" "$OUT/${NAME}_${VERSION}_${ARCH}.deb"
