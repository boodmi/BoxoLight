#!/bin/bash
# BoxoLight: build the Windows installer (dist/BoxoLight-Setup-x64.exe) from
# dist/BoxoLight, which scripts/package-win-cross.sh makes.
#
# Needs makensis. Without root: apt-get download nsis nsis-common and unpack
# both with dpkg-deb -x into .toolchain/nsis.
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${BOXO_TOOLCHAIN:-$ROOT/.toolchain}"
SRC="$ROOT/dist/BoxoLight"
OUT="$ROOT/dist/BoxoLight-Setup-x64.exe"

BASE_VERSION="$(tr -d ' \r\n' < "$ROOT/app/version.txt")"
VERSION="$BASE_VERSION"

[ -f "$SRC/BoxoLight.exe" ] || { echo "Run scripts/package-win-cross.sh first"; exit 1; }

if [ -x "$TC/nsis/usr/bin/makensis" ]; then
    MAKENSIS="$TC/nsis/usr/bin/makensis"
    export NSISDIR="$TC/nsis/usr/share/nsis"
else
    MAKENSIS="$(command -v makensis)" || { echo "makensis not found"; exit 1; }
fi

rm -f "$OUT"
"$MAKENSIS" -V2 -DVERSION="$VERSION" -DVIVERSION="$BASE_VERSION.0" \
    -DSRCDIR="$SRC" -DOUTFILE="$OUT" -DICON="$ROOT/app/boxolight.ico" \
    "$ROOT/scripts/boxolight.nsi"

ls -la "$OUT"
