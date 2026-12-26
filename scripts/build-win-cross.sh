#!/bin/bash
# BoxoLight: cross-compile the Windows x64 client on Linux with llvm-mingw.
#
# Expects in .toolchain/ (see README.md):
#   llvm-mingw/               https://github.com/mstorsjo/llvm-mingw (ucrt, x86_64 host)
#   qt/<ver>/gcc_64           Qt for Linux (host tools: qmake, moc, rcc, qmlcachegen)
#   qt/<ver>/llvm-mingw_64    Qt for Windows built with llvm-mingw
# and the prebuilt Windows dependencies in libs/windows (setup-deps.ps1 layout).
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="$ROOT/.toolchain"
QT_VER="${QT_VER:-6.11.3}"
QT_HOST="$TC/qt/$QT_VER/gcc_64"
QT_WIN="$TC/qt/$QT_VER/llvm-mingw_64"
BUILD="$ROOT/build/win-cross"
MAKE="${MAKE:-$(command -v make || echo "$TC/sysroot/usr/bin/make")}"

export PATH="$TC/llvm-mingw/bin:$PATH"

mkdir -p "$BUILD"

# Point the Linux qmake at the Windows Qt
cat > "$BUILD/target_qt.conf" <<EOF
[Paths]
Prefix=$QT_WIN
HostPrefix=$QT_HOST
HostData=$QT_WIN
Sysroot=
SysrootifyPrefix=false
TargetSpec=win32-clang-g++
HostSpec=linux-g++
EOF

# The version number is baked into the Makefile of app/ as a define, and
# neither qmake nor make notices that app/version.txt has changed: without
# this the program keeps calling itself by the old number.
if [ -f "$BUILD/app/Makefile" ] && [ "$ROOT/app/version.txt" -nt "$BUILD/app/Makefile" ]; then
    rm -f "$BUILD"/app/Makefile*
    touch "$ROOT/app/main.cpp" "$ROOT/app/host/boxoupdater.cpp" \
          "$ROOT/app/backend/systemproperties.cpp" "$ROOT/app/backend/autoupdatechecker.cpp"
fi

cd "$BUILD"
"$QT_HOST/bin/qmake" -qtconf "$BUILD/target_qt.conf" "$ROOT/moonlight-qt.pro" \
    CONFIG+=release CONFIG-=debug_and_release CONFIG-=force_debug_info \
    QMAKE_CC=x86_64-w64-mingw32-clang QMAKE_CXX=x86_64-w64-mingw32-clang++ \
    QMAKE_LINK=x86_64-w64-mingw32-clang++ QMAKE_LINK_C=x86_64-w64-mingw32-clang \
    QMAKE_RC=x86_64-w64-mingw32-windres QMAKE_AR="llvm-ar cqs" \
    "INCLUDEPATH+=$ROOT/scripts/mingw-compat"
"$MAKE" -j"$(nproc)" "$@"
