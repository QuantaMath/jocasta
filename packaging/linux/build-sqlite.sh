#!/usr/bin/env bash
# Builds a static SQLite with FTS5 for release packaging.
# Usage: build-sqlite.sh <prefix> [work-dir]
set -euo pipefail

version="${SQLITE_VERSION:-3460100}"
year="${SQLITE_YEAR:-2024}"
prefix="${1:?usage: build-sqlite.sh <prefix> [work-dir]}"
work="${2:-$(mktemp -d)}"
src="$work/sqlite-amalgamation-$version"
archive="$work/sqlite-amalgamation-$version.zip"

if [ ! -f "$src/sqlite3.c" ]; then
    mkdir -p "$work"
    curl -fL --retry 3 -o "$archive" \
        "https://www.sqlite.org/$year/sqlite-amalgamation-$version.zip"
    unzip -q -o "$archive" -d "$work"
fi

# FTS5 carries the trigram tokenizer that the schema relies on.
"${CC:-cc}" -O2 -fPIC -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_RTREE \
    -DSQLITE_THREADSAFE=1 -c "$src/sqlite3.c" -o "$work/sqlite3.o"
mkdir -p "$prefix/lib" "$prefix/include"
ar rcs "$prefix/lib/libsqlite3.a" "$work/sqlite3.o"
cp "$src/sqlite3.h" "$prefix/include/"
