#!/usr/bin/env bash
# Cut a release: bump the project version in CMakeLists.txt, commit it on main,
# tag v<version> and push both. The Distributions workflow builds the binaries
# and publishes them in the GitHub release of that tag.
#
# Usage: scripts/release.sh [version]
#   version    X.Y.Z or vX.Y.Z (default: the current version with the patch
#              bumped by one). Only the patch part keeps the plugin ABI; a new
#              minor version changes the ABI minor (plugins must be rebuilt).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

current="$(scripts/version.sh)"
if [ $# -ge 1 ]; then
    version="${1#v}"
else
    IFS=. read -r major minor patch <<< "$current"
    version="$major.$minor.$(( ${patch:-0} + 1 ))"
fi
if ! [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "invalid version '$version' (expected X.Y.Z)" >&2
    exit 1
fi
tag="v$version"
if [ "$version" = "$current" ]; then
    echo "version $version is already current" >&2
    exit 1
fi
if git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
    echo "tag $tag already exists" >&2
    exit 1
fi
branch="$(git rev-parse --abbrev-ref HEAD)"
if [ "$branch" != "main" ]; then
    echo "release from main (current branch: $branch)" >&2
    exit 1
fi
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "working tree has uncommitted changes" >&2
    exit 1
fi

sed -i -E \
    -e "s/^(project\(radapter[[:space:]]+VERSION[[:space:]]+)[0-9][0-9.]*/\1$version/" \
    -e "s/^([[:space:]]*VERSION[[:space:]]+)[0-9][0-9.]*/\1$version/" \
    CMakeLists.txt
if [ "$(scripts/version.sh)" != "$version" ]; then
    echo "could not update the version in CMakeLists.txt" >&2
    exit 1
fi

git commit -q -am "release $tag"
git tag -a "$tag" -m "release $tag"
git push origin main
git push origin "$tag"
echo "released $tag"
