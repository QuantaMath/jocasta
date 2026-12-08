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

# MuPDF folds bundled third-party decoders into libmupdf.so and exports their
# symbols. libjpeg is the damaging one: its unversioned jpeg_* entry points take
# over any other libjpeg caller in the process, and a v80 caller then fails at
# the first call. Hide the bundled decoders and keep everything else, which is
# MuPDF's own API plus its font blobs.
exports="$work/mupdf-exports.map"
{
    echo "{"
    echo "  local:"
    echo "    jpeg_*; jinit_*; jcopy_*; jdiv_round_up; jround_up;"
    echo "    opj_*; png_*; inflate*; deflate*; crc32*; adler32*; zlib*;"
    echo "    jbig2_*; lcms2_*; cms*; hb_*; FT_*; xml*; fz_*_internal;"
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
