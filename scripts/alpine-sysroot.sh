#!/usr/bin/env bash
# Create an Alpine rootfs with musl-dev, libstdc++-dev and gcc for
# RADAPTER_ALPINE_SYSROOT (both architectures are fetched on the build host,
# no emulation).
#
# Usage: scripts/alpine-sysroot.sh <amd64|arm64> <out-dir>
set -euo pipefail

ARCH=${1:?usage: alpine-sysroot.sh <amd64|arm64> <out-dir>}
OUT=${2:?usage: alpine-sysroot.sh <amd64|arm64> <out-dir>}
case "$ARCH" in
    amd64|arm64) ;;
    *) echo "unknown arch: $ARCH (expected amd64 or arm64)" >&2; exit 1 ;;
esac

rm -rf "$OUT"
mkdir -p "$OUT"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
docker buildx build "$ROOT" --platform linux/amd64 \
    --build-arg "TARGETARCH=$ARCH" \
    -f - --output "type=local,dest=$OUT" <<'DOCKER'
FROM --platform=$BUILDPLATFORM alpine:3.22 AS prep
ARG TARGETARCH
RUN set -eux; \
    case "$TARGETARCH" in amd64) A=x86_64 ;; arm64) A=aarch64 ;; esac; \
    mkdir -p /out/etc/apk && cp -a /etc/apk/. /out/etc/apk/; \
    apk add --no-cache --allow-untrusted --root /out --initdb --no-scripts \
        --arch "$A" musl-dev libstdc++-dev gcc; \
    rm -rf /out/dev /out/media /out/mnt /out/proc /out/sys /out/tmp
FROM scratch AS out
COPY --from=prep /out/ /
DOCKER
echo "Alpine sysroot -> $OUT"
