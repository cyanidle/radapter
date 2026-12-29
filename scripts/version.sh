#!/usr/bin/env bash
# Print the project version (from project(... VERSION ...) in CMakeLists.txt).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
version="$(sed -nE 's/^project\(radapter[[:space:]]+VERSION[[:space:]]+([0-9]+(\.[0-9]+)*).*/\1/p' "$ROOT/CMakeLists.txt" | head -n1)"
if [ -z "$version" ]; then
    version="$(sed -nE 's/^[[:space:]]*VERSION[[:space:]]+([0-9]+(\.[0-9]+)*).*/\1/p' "$ROOT/CMakeLists.txt" | head -n1)"
fi
if [ -z "$version" ]; then
    echo "no project(radapter VERSION ...) in CMakeLists.txt" >&2
    exit 1
fi
echo "$version"
