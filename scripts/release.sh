#!/usr/bin/env bash
# Cuts a release from main: bumps the CMake version, commits, tags, and pushes.
# Usage: scripts/release.sh <major.minor.patch>
set -euo pipefail

version="${1:-}"
if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "usage: $0 <major.minor.patch>   (for example: $0 0.2.0)" >&2
    exit 2
fi

root="$(git rev-parse --show-toplevel)"
cd "$root"
tag="v$version"

if [ "$(git rev-parse --abbrev-ref HEAD)" != "main" ]; then
    echo "release: switch to main first" >&2
    exit 1
fi
if [ -n "$(git status --porcelain)" ]; then
    echo "release: the working tree has uncommitted changes" >&2
    exit 1
fi

git fetch --quiet origin main
if [ "$(git rev-parse HEAD)" != "$(git rev-parse origin/main)" ]; then
    echo "release: main is not in sync with origin/main" >&2
    exit 1
fi
if git rev-parse --verify --quiet "refs/tags/$tag" >/dev/null; then
    echo "release: tag $tag already exists" >&2
    exit 1
fi

current="$(sed -nE 's/^project\(jocasta VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt)"
if [ "$current" != "$version" ]; then
    sed -i -E "s/^project\(jocasta VERSION [0-9]+\.[0-9]+\.[0-9]+/project(jocasta VERSION $version/" CMakeLists.txt
    git add CMakeLists.txt
    git commit -m "Release $tag"
fi

git tag -a "$tag" -m "Jocasta $version"
git push origin main
git push origin "$tag"

cat <<EOF
release: $tag pushed.

GitHub Actions is building the AppImage and Windows installer. Watch it with:
  gh run list --workflow=release.yml --limit 1
  gh run watch <run-id>

Release page once it finishes:
  https://github.com/QuantaMath/jocasta/releases/tag/$tag

Stable downloads:
  https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-x86_64.AppImage
  https://github.com/QuantaMath/jocasta/releases/latest/download/Jocasta-Setup.exe
  https://github.com/QuantaMath/jocasta/releases/latest/download/SHA256SUMS
EOF
