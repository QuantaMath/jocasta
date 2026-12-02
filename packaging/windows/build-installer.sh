#!/usr/bin/env bash
# Builds the NSIS installer inside an MSYS2 UCRT64 shell.
# Usage: build-installer.sh <version> [dist-dir] [out-dir]
set -euo pipefail

version="${1:?usage: build-installer.sh <version> [dist-dir] [out-dir]}"
dist_dir="${2:-dist-win}"
out_dir="${3:-.}"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

IFS=. read -r major minor patch <<<"$version"
version4="$major.$minor.$patch.0"

winpath() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -w "$1"
    else
        printf '%s' "$1"
    fi
}

makensis -DVERSION="$version" -DVERSION4="$version4" \
    -DDIST_DIR="$(winpath "$(cd "$dist_dir" && pwd)")" \
    -DOUT_DIR="$(winpath "$(cd "$out_dir" && pwd)")" \
    -DICON_FILE="$(winpath "$here/../jocasta.ico")" \
    "$here/jocasta.nsi"
