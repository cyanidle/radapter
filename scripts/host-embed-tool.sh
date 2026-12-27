#!/usr/bin/env bash
# Build radapter-embed for the build host into <build-dir>/bin/radapter-embed.
# Cross builds (SDK, plugins, static core) cannot run the target's tool and take
# its path through -DRADAPTER_EMBED_TOOL. The tool links only zstd; the rest of
# the configure is the normal one with the GUI, JIT and the CAN backends off so
# it needs neither Qt nor the Lua VM.
#
# Usage: scripts/host-embed-tool.sh <build-dir> [extra cmake args...]
#   JOBS, CPM_SOURCE_CACHE as for the other build scripts.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIR="${1:?build directory}"
shift
CPM_CACHE="${CPM_SOURCE_CACHE:-$HOME/.cache/CPM}"
JOBS="${JOBS:-$(nproc)}"

cmake -G Ninja -S "$ROOT" -B "$DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCPM_SOURCE_CACHE="$CPM_CACHE" \
    -DRADAPTER_GUI=OFF \
    -DRADAPTER_PQ=OFF \
    -DRADAPTER_JIT=OFF -DRADAPTER_SQL_PLUGINS=sqlite -DRADAPTER_CAN_PLUGINS= \
    "$@"
cmake --build "$DIR" --target radapter-embed -j"$JOBS"
