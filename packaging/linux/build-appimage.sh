#!/usr/bin/env bash
# Builds Jocasta-<version>-x86_64.AppImage.
# Usage: build-appimage.sh [version]
set -euo pipefail

version="${1:-0.1.0}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
build_dir="${BUILD_DIR:-$root/build-release}"
work_dir="${WORK_DIR:-$root/build/appimage}"
tools_dir="${TOOLS_DIR:-$root/build/appimage-tools}"
mupdf_root="${MUPDF_ROOT:-$work_dir/mupdf}"
sqlite_root="${SQLITE_ROOT:-$work_dir/sqlite}"
appdir="$work_dir/AppDir"
output_dir="${OUTPUT_DIR:-$root}"

if [ ! -f "$mupdf_root/lib/libmupdf.so" ]; then
    "$root/packaging/linux/build-mupdf.sh" "$mupdf_root" "$work_dir/mupdf-build"
fi
if [ ! -f "$sqlite_root/lib/libsqlite3.a" ]; then
    "$root/packaging/linux/build-sqlite.sh" "$sqlite_root" "$work_dir/sqlite-build"
fi

cmake -S "$root" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DJOCASTA_MUPDF_ROOT="$mupdf_root" \
    -DJOCASTA_SQLITE_ROOT="$sqlite_root"
cmake --build "$build_dir" --target jocasta -j"$(nproc)"

rm -rf "$appdir"
mkdir -p "$appdir/usr/bin" \
         "$appdir/usr/lib" \
         "$appdir/usr/share/applications" \
         "$appdir/usr/share/icons/hicolor/512x512/apps"
install -m 0755 "$build_dir/jocasta" "$appdir/usr/bin/jocasta"
install -m 0644 "$root/packaging/jocasta.desktop" "$appdir/usr/share/applications/jocasta.desktop"
install -m 0644 "$root/packaging/jocasta.png" "$appdir/usr/share/icons/hicolor/512x512/apps/jocasta.png"
cp "$root/packaging/jocasta.desktop" "$appdir/jocasta.desktop"
cp "$root/packaging/jocasta.png" "$appdir/jocasta.png"
cp -a "$mupdf_root"/lib/libmupdf.so* "$appdir/usr/lib/"

mkdir -p "$tools_dir"
linuxdeploy="${LINUXDEPLOY:-$tools_dir/linuxdeploy-x86_64.AppImage}"
appimagetool="${APPIMAGETOOL:-$tools_dir/appimagetool-x86_64.AppImage}"
if [ ! -x "$linuxdeploy" ]; then
    curl -fL --retry 3 -o "$linuxdeploy" \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
    chmod +x "$linuxdeploy"
fi
if [ ! -x "$appimagetool" ]; then
    curl -fL --retry 3 -o "$appimagetool" \
        "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
    chmod +x "$appimagetool"
fi

export APPIMAGE_EXTRACT_AND_RUN=1
export ARCH=x86_64
export VERSION="$version"

"$linuxdeploy" --appdir "$appdir" \
    --executable "$appdir/usr/bin/jocasta" \
    --desktop-file "$appdir/usr/share/applications/jocasta.desktop" \
    --icon-file "$appdir/usr/share/icons/hicolor/512x512/apps/jocasta.png"

mkdir -p "$output_dir"
"$appimagetool" --no-appstream "$appdir" \
    "$output_dir/Jocasta-${version}-x86_64.AppImage"
