#!/bin/bash
# BoxoLight: build the macOS app (Intel + Apple Silicon) and a disk image.
#
# Runs on macOS; .github/workflows/macos.yml runs it for every release.
# Needs the Xcode command line tools and Qt 6 (qmake and macdeployqt in PATH).
# The prebuilt FFmpeg/SDL/OpenSSL come from moonlight-qt-deps (setup-deps.py).
#
# The app is signed ad hoc only: without an Apple Developer ID macOS asks to
# confirm the first start (right click - Open, or System Settings - Privacy
# and Security - Open Anyway).
#
# Usage: scripts/build-mac.sh
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="$(cat "$ROOT/app/version.txt")"
BUILD="$ROOT/build/mac"
DIST="$ROOT/dist"

cd "$ROOT"
if [ ! -d libs/mac/lib ]; then
    python3 setup-deps.py
fi

rm -rf "$BUILD"
mkdir -p "$BUILD" "$DIST"
cd "$BUILD"

qmake "$ROOT/moonlight-qt.pro" CONFIG+=release QMAKE_APPLE_DEVICE_ARCHS="x86_64 arm64"
make -j"$(sysctl -n hw.logicalcpu)"

APP="$BUILD/app/BoxoLight.app"
[ -d "$APP" ] || { echo "No app bundle at $APP" >&2; exit 1; }

macdeployqt "$APP" -qmldir="$ROOT/app/gui"
find "$APP" -name '*.dSYM' -prune -exec rm -rf {} +
# Database drivers nobody uses here (and whose own libraries aren't on the Mac)
rm -rf "$APP/Contents/PlugIns/sqldrivers"

codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict "$APP"
lipo -archs "$APP/Contents/MacOS/BoxoLight"

STAGE="$BUILD/dmg"
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"

rm -f "$DIST/BoxoLight-macOS.dmg"
hdiutil create -volname "BoxoLight $VERSION" -srcfolder "$STAGE" -ov -format UDZO "$DIST/BoxoLight-macOS.dmg"
echo "Built $DIST/BoxoLight-macOS.dmg"
