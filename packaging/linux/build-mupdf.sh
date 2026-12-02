#!/usr/bin/env bash
# Builds MuPDF as a shared library with bundled third-party code.
# Usage: build-mupdf.sh <prefix> [work-dir]
set -euo pipefail

version="${MUPDF_VERSION:-1.27.0}"
prefix="${1:?usage: build-mupdf.sh <prefix> [work-dir]}"
work="${2:-$(mktemp -d)}"
src="$work/mupdf-$version-source"
archive="$work/mupdf-$version-source.tar.gz"

if [ ! -d "$src" ]; then
    mkdir -p "$work"
    curl -fL --retry 3 -o "$archive" \
        "https://mupdf.com/downloads/archive/mupdf-$version-source.tar.gz"
    tar -xzf "$archive" -C "$work"
fi

make -C "$src" -j"${JOBS:-$(nproc)}" \
    build=release shared=yes HAVE_X11=no HAVE_GL=no HAVE_CURL=no libs

rm -rf "$prefix"
mkdir -p "$prefix/lib" "$prefix/include"
cp -a "$src/include/." "$prefix/include/"
cp -a "$src"/build/shared-release/libmupdf.so* "$prefix/lib/"
rm -f "$prefix/lib/"*.in
