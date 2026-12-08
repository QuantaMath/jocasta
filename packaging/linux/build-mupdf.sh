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

# MuPDF folds its bundled libjpeg (v90) into libmupdf.so and exports the
# unversioned jpeg_* symbols. Any other libjpeg caller in the process then binds
# to those and fails at the first call, so only the MuPDF API may stay visible.
# The switch has to reach the final link, which is why it goes through LDFLAGS
# rather than a second pass over the finished library.
exports="$work/mupdf-exports.map"
{
    echo "{"
    echo "  global: fz_*; pdf_*; html_*; epub_*; svg_*; xps_*; cbz_*; ocg_*;"
    echo "  local: *;"
    echo "};"
} > "$exports"

make -C "$src" -j"${JOBS:-$(nproc)}" \
    build=release shared=yes HAVE_X11=no HAVE_GL=no HAVE_CURL=no \
    LDFLAGS="-Wl,--version-script=$exports" libs

lib="$src/build/shared-release/libmupdf.so"
if nm -D --defined-only "$lib" | grep -qE " T jpeg_(CreateDecompress|read_header)"; then
    echo "build-mupdf: libmupdf.so still exports libjpeg symbols; the build" >&2
    echo "            would let MuPDF hijack every other JPEG caller" >&2
    exit 1
fi

rm -rf "$prefix"
mkdir -p "$prefix/lib" "$prefix/include"
cp -a "$src/include/." "$prefix/include/"
cp -a "$src"/build/shared-release/libmupdf.so* "$prefix/lib/"
rm -f "$prefix/lib/"*.in
