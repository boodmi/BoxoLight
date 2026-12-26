#!/bin/bash
# BoxoLight: collect the cross-compiled client and everything it needs to run
# into dist/BoxoLight (the Linux-side equivalent of windeployqt).
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="$ROOT/.toolchain"
QT_VER="${QT_VER:-6.11.3}"
QT_WIN="$TC/qt/$QT_VER/llvm-mingw_64"
DEPS="$ROOT/libs/windows/lib/x64"
MINGW_BIN="$TC/llvm-mingw/x86_64-w64-mingw32/bin"
OBJDUMP="$TC/llvm-mingw/bin/llvm-objdump"
OUT="$ROOT/dist/BoxoLight"

rm -rf "$OUT"
mkdir -p "$OUT"

cp "$ROOT/build/win-cross/app/release/BoxoLight.exe" "$OUT/"
"$TC/llvm-mingw/bin/llvm-strip" "$OUT/BoxoLight.exe"
cp "$ROOT/app/SDL_GameControllerDB/gamecontrollerdb.txt" "$OUT/"
cp "$ROOT/LICENSE" "$OUT/LICENSE.txt"

# Qt plugins
for p in platforms/qwindows.dll platforms/qoffscreen.dll imageformats/qsvg.dll imageformats/qico.dll \
         iconengines/qsvgicon.dll tls/qopensslbackend.dll networkinformation/qnetworklistmanager.dll; do
    mkdir -p "$OUT/$(dirname $p)"
    cp "$QT_WIN/plugins/$p" "$OUT/$p"
done

# QML modules used by the UI (Material style only)
mkdir -p "$OUT/qml"
for m in QtQml QtQuick QtCore; do
    [ -d "$QT_WIN/qml/$m" ] && cp -r "$QT_WIN/qml/$m" "$OUT/qml/"
done
for style in Fusion Imagine Universal Windows FluentWinUI3 iOS macOS designer; do
    rm -rf "$OUT/qml/QtQuick/Controls/$style"
done
rm -rf "$OUT/qml/QtQuick/NativeStyle" "$OUT/qml/QtQuick/Dialogs" "$OUT/qml/QtQuick/Particles" \
       "$OUT/qml/QtQuick/Scene2D" "$OUT/qml/QtQuick/Scene3D" "$OUT/qml/QtQuick/LocalStorage" \
       "$OUT/qml/QtQuick/tooling" "$OUT/qml/QtQuick/Shapes/DesignHelpers" "$OUT/qml/QtQuick/VectorImage" \
       "$OUT/qml/QtQml/XmlListModel" "$OUT/qml/QtQuick/Effects" "$OUT/qml/QtQuick/Timeline" 2>/dev/null || true
find "$OUT/qml" \( -name '*.qmltypes' -o -name '*.pdb' -o -name '*.debug' -o -name '*d.dll.debug' \) -delete

# The DLLs of our prebuilt dependencies that are loaded at run time rather than imported
cp "$DEPS"/libssl-3-x64.dll "$DEPS"/libcrypto-3-x64.dll "$DEPS"/SDL3.dll "$OUT/"

# Now pull in everything that is imported, transitively
resolve() {
    local name="$1" dir
    for dir in "$QT_WIN/bin" "$DEPS" "$MINGW_BIN" "$TC/vcredist"; do
        if [ -f "$dir/$name" ]; then echo "$dir/$name"; return; fi
        # Windows doesn't care about case, but we do
        local hit
        hit=$(find "$dir" -maxdepth 1 -iname "$name" 2>/dev/null | head -1)
        if [ -n "$hit" ]; then echo "$hit"; return; fi
    done
}

changed=1
while [ $changed = 1 ]; do
    changed=0
    while read -r bin; do
        for dll in $("$OBJDUMP" -p "$bin" 2>/dev/null | sed -n 's/^\s*DLL Name: //p'); do
            [ -n "$(find "$OUT" -maxdepth 1 -iname "$dll" | head -1)" ] && continue
            src=$(resolve "$dll")
            if [ -n "$src" ]; then
                cp "$src" "$OUT/"
                changed=1
            fi
        done
    done < <(find "$OUT" -iname '*.dll' -o -iname '*.exe')
done

echo "Imports that are expected to come from Windows itself:"
find "$OUT" -iname '*.dll' -o -iname '*.exe' | while read -r bin; do
    "$OBJDUMP" -p "$bin" | sed -n 's/^\s*DLL Name: //p'
done | tr 'A-Z' 'a-z' | sort -u | while read -r dll; do
    [ -z "$(find "$OUT" -iname "$dll" | head -1)" ] && echo "  $dll"
done | tr '\n' ' '
echo

# Sunshine, the program that serves the screen in host mode. BoxoLight finds
# it in the "sunshine" folder next to itself. Unpack the portable build from
# https://github.com/LizardByte/Sunshine/releases into .toolchain/sunshine-win
# to have it bundled.
if [ -f "$TC/sunshine-win/sunshine.exe" ]; then
    echo "Bundling Sunshine"
    cp -a "$TC/sunshine-win" "$OUT/sunshine"
fi

du -sh "$OUT"
