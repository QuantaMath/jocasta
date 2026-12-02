#!/usr/bin/env bash
# Copies a Windows executable and every MSYS2 runtime DLL it needs.
# Usage: collect-dlls.sh <exe> <destination>
set -euo pipefail

exe="${1:?usage: collect-dlls.sh <exe> <destination>}"
dest="${2:?usage: collect-dlls.sh <exe> <destination>}"
mkdir -p "$dest"
cp "$exe" "$dest/"

# Walk the dependency graph until no new DLL from MINGW_PREFIX appears.
copy=1
while [ "$copy" -eq 1 ]; do
    copy=0
    for item in "$dest"/*.exe "$dest"/*.dll; do
        [ -e "$item" ] || continue
        while IFS= read -r dll; do
            [ -n "$dll" ] || continue
            base="$(basename "$dll")"
            if [ ! -e "$dest/$base" ]; then
                cp "$dll" "$dest/$base"
                copy=1
            fi
        done < <(ldd "$item" 2>/dev/null | awk '{print $3}' | grep -i 'ucrt64\|mingw64' || true)
    done
done
