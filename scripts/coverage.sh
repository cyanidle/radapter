#!/usr/bin/env bash
# Measure line coverage of the test suite with Clang's source-based coverage.
# Configures and builds build-coverage/ with RADAPTER_COVERAGE=ON, runs ctest,
# merges the raw profiles and writes a text summary, an LCOV tracefile and an
# HTML report into out/coverage/.
#
#   scripts/coverage.sh                  # full ctest run
#   scripts/coverage.sh -R sql           # arguments are forwarded to ctest
#   CMAKE_ARGS="-DRADAPTER_GUI=OFF" scripts/coverage.sh
#
# llvm-cov prints "warning: N functions have mismatched data": expected, the
# header inline functions are compiled into several instrumented modules (the
# SDK, the executable, the plugins built both into the executable and as a
# runtime .so), so the merged profile carries more than one hash per name.
#
# Env: BUILD_DIR (build-coverage), OUT_DIR (out/coverage), BUILD_JOBS (nproc),
#      CC/CXX (clang/clang++), CMAKE_ARGS.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build-coverage}"
OUT_DIR="${OUT_DIR:-$ROOT/out/coverage}"
JOBS="${BUILD_JOBS:-$(nproc)}"
export CC="${CC:-clang}" CXX="${CXX:-clang++}"

case "$BUILD_DIR" in /*) ;; *) BUILD_DIR="$ROOT/$BUILD_DIR" ;; esac
case "$OUT_DIR" in /*) ;; *) OUT_DIR="$ROOT/$OUT_DIR" ;; esac

for tool in llvm-profdata llvm-cov readelf; do
    command -v "$tool" >/dev/null || { echo "missing $tool (install the llvm tools and binutils)" >&2; exit 1; }
done

# shellcheck disable=SC2086
cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DRADAPTER_COVERAGE=ON \
    ${CMAKE_ARGS:-}

if ! grep -q '^RADAPTER_COVERAGE_KIND:INTERNAL=llvm' "$BUILD_DIR/CMakeCache.txt"; then
    echo "this build uses gcov instrumentation; scripts/coverage.sh needs CC=clang CXX=clang++" >&2
    exit 1
fi

cmake --build "$BUILD_DIR" -j "$JOBS"

PROF_DIR="$BUILD_DIR/coverage-profraw"
rm -rf "$PROF_DIR"
mkdir -p "$PROF_DIR"

rc=0
(cd "$BUILD_DIR" && LLVM_PROFILE_FILE="$PROF_DIR/%p-%m.profraw" \
    ctest --output-on-failure "$@") || rc=$?

shopt -s nullglob
profraws=("$PROF_DIR"/*.profraw)
if [ ${#profraws[@]} -eq 0 ]; then
    echo "no .profraw files were produced in $PROF_DIR" >&2
    exit 1
fi
llvm-profdata merge -sparse "${profraws[@]}" -o "$BUILD_DIR/coverage.profdata"

# Every instrumented module (the SDK, the plugins, the executable, the C++
# tests) carries its own counters and must be handed to llvm-cov; a binary
# built before the coverage flags (the host radapter-luac tool from deps/) has
# no mapping section and is skipped.
objects=()
for f in "$BUILD_DIR"/bin/*; do
    [ -f "$f" ] && [ -x "$f" ] || continue
    readelf -S -W "$f" 2>/dev/null | grep -q __llvm_covmap || continue
    objects+=("--object=$f")
done

# Fetch deps, generated sources and the host-only embed tool are not engine code.
IGNORE='(^|/)(\.cache|_deps|_info|_embed|_scripts|deps|build[^/]*)/|^/usr/|(^|/)src/embed/embed_tool\.cpp$'
ARGS=("--instr-profile=$BUILD_DIR/coverage.profdata" "${objects[@]}" "--ignore-filename-regex=$IGNORE")

mkdir -p "$OUT_DIR"
llvm-cov report "${ARGS[@]}" | tee "$OUT_DIR/summary.txt"
llvm-cov export --format=lcov "${ARGS[@]}" > "$OUT_DIR/lcov.info"
rm -rf "$OUT_DIR/html"
llvm-cov show --format=html --output-dir "$OUT_DIR/html" "${ARGS[@]}" >/dev/null

echo "coverage report: $OUT_DIR (summary.txt, lcov.info, html/index.html)"
exit "$rc"
