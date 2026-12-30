#!/bin/bash
# BoxoLight: package the Linux client built by scripts/build-linux.sh as a .deb
# (the Linux-side equivalent of windeployqt + an installer).
#
# The package is self-contained as far as Qt goes: the Qt runtime the client was
# built with is bundled under /opt/boxolight, everything else (SDL2, FFmpeg, ...)
# comes from the distribution through Depends.
#
#   /opt/boxolight/boxolight        the client (RUNPATH $ORIGIN/lib)
#   /opt/boxolight/qt.conf          points Qt at the bundled plugins/ and qml/
#   /opt/boxolight/{lib,plugins,qml}
#   /usr/bin/boxolight              -> /opt/boxolight/boxolight
#   /usr/share/applications/com.boxolith.BoxoLight.desktop
#   /usr/share/icons/hicolor/256x256/apps/boxolight.png
#
# Environment:
#   BOXO_TOOLCHAIN     toolchain dir (default: .toolchain)
#   BOXO_DEB_MAINTAINER  Maintainer field (default: Boxolith <info@boxolith.com>)
set -e
export LC_ALL=C
umask 022

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${BOXO_TOOLCHAIN:-$ROOT/.toolchain}"
QT_VER="${QT_VER:-6.11.3}"
QT="$TC/qt/$QT_VER/gcc_64"
SYSROOT="$TC/linux-sysroot"
DEBS="$TC/linux-debs"
TRIPLE=x86_64-linux-gnu
BIN="$ROOT/build/linux/app/boxolight"
STRIP="$TC/llvm-mingw/bin/llvm-strip"
PATCHELF="$SYSROOT/hosttools/usr/bin/patchelf"

PKG=boxolight
VERSION="$(tr -d ' \r\n' < "$ROOT/app/version.txt")"
ARCH=amd64
STAGE="$ROOT/build/deb/${PKG}_${VERSION}_${ARCH}"
APP="$STAGE/opt/boxolight"
OUT="$ROOT/dist/${PKG}_${VERSION}_${ARCH}.deb"

[ -x "$BIN" ] || { echo "Missing $BIN, run scripts/build-linux.sh first" >&2; exit 1; }
[ -x "$PATCHELF" ] || { echo "Missing $PATCHELF, run scripts/build-linux.sh first" >&2; exit 1; }

rm -rf "$STAGE"
mkdir -p "$APP/lib" "$APP/plugins" "$APP/qml" "$STAGE/DEBIAN" "$ROOT/dist"

# ---------------------------------------------------------------------------
# The client
# ---------------------------------------------------------------------------
cp "$BIN" "$APP/boxolight"
"$STRIP" "$APP/boxolight"
"$PATCHELF" --set-rpath '$ORIGIN/lib' "$APP/boxolight"

# Same layout as a Qt prefix, so the RUNPATHs of Qt's own plugins keep working
cat > "$APP/qt.conf" <<EOF
[Paths]
Prefix=.
Libraries=lib
Plugins=plugins
QmlImports=qml
EOF

# ---------------------------------------------------------------------------
# Qt plugins
# ---------------------------------------------------------------------------
for p in platforms/libqxcb.so platforms/libqwayland.so platforms/libqoffscreen.so \
         xcbglintegrations wayland-decoration-client wayland-graphics-integration-client \
         wayland-shell-integration \
         imageformats/libqsvg.so imageformats/libqico.so imageformats/libqjpeg.so imageformats/libqgif.so \
         iconengines/libqsvgicon.so tls/libqopensslbackend.so \
         platforminputcontexts platformthemes/libqxdgdesktopportal.so \
         networkinformation/libqnetworkmanager.so; do
    mkdir -p "$APP/plugins/$(dirname "$p")"
    cp -r "$QT/plugins/$p" "$APP/plugins/$p"
done

# ---------------------------------------------------------------------------
# QML modules used by the UI (Material style, with Basic as its fallback)
# ---------------------------------------------------------------------------
for m in QtQml QtQuick QtCore; do
    [ -d "$QT/qml/$m" ] && cp -r "$QT/qml/$m" "$APP/qml/"
done
for style in Fusion Imagine Universal Windows FluentWinUI3 iOS macOS designer; do
    rm -rf "$APP/qml/QtQuick/Controls/$style"
done
rm -rf "$APP/qml/QtQuick/NativeStyle" "$APP/qml/QtQuick/Dialogs" "$APP/qml/QtQuick/Particles" \
       "$APP/qml/QtQuick/Scene2D" "$APP/qml/QtQuick/Scene3D" "$APP/qml/QtQuick/LocalStorage" \
       "$APP/qml/QtQuick/tooling" "$APP/qml/QtQuick/Shapes/DesignHelpers" "$APP/qml/QtQuick/VectorImage" \
       "$APP/qml/QtQml/XmlListModel" "$APP/qml/QtQuick/Effects" "$APP/qml/QtQuick/Timeline" 2>/dev/null || true
find "$APP" \( -name '*.qmltypes' -o -name '*.debug' -o -name '*.prl' \) -delete

# ---------------------------------------------------------------------------
# Qt libraries: everything that is imported from the Qt prefix, transitively
# ---------------------------------------------------------------------------
is_elf() { [ "$(head -c4 "$1" 2>/dev/null | od -An -c | tr -d ' ')" = '177ELF' ]; }
elf_files() {
    # $1: directory. Prints every ELF file in it.
    find "$1" -type f | while read -r f; do
        if is_elf "$f"; then echo "$f"; fi
    done
}
needed() { readelf -d "$1" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

changed=1
while [ $changed = 1 ]; do
    changed=0
    while read -r elf; do
        for so in $(needed "$elf"); do
            [ -e "$APP/lib/$so" ] && continue
            if [ -e "$QT/lib/$so" ]; then
                cp -L "$QT/lib/$so" "$APP/lib/$so"
                changed=1
            fi
        done
    done < <(elf_files "$APP")
done

# ---------------------------------------------------------------------------
# The host engine (Sunshine), shipped as a part of BoxoLight and not as a
# program of its own: no desktop entry, no icon, no systemd unit, no /usr/bin
# command. $BOXO_TOOLCHAIN/sunshine-linux/sunshine.deb is the upstream package
# it is taken from.
#
#   /opt/boxolight/sunshine/sunshine   the binary
#   /usr/share/sunshine                its assets (the path is compiled in)
#   /usr/lib/udev/rules.d, /usr/lib/modules-load.d   virtual input devices
#
# These paths are the ones of the upstream "sunshine" package, hence the
# Conflicts/Replaces below: installing BoxoLight takes that package's place.
# ---------------------------------------------------------------------------
EXTRA_DEPENDS="${BOXO_EXTRA_DEPENDS:-}"
SUNSHINE_DEPENDS=""
SUNSHINE_DEB="$TC/sunshine-linux/sunshine.deb"
if [ -f "$SUNSHINE_DEB" ]; then
    echo "== Embedding the host engine from $SUNSHINE_DEB"
    SUN="$ROOT/build/deb/sunshine-extract"
    rm -rf "$SUN"
    mkdir -p "$SUN"
    dpkg-deb -x "$SUNSHINE_DEB" "$SUN"
    mkdir -p "$APP/sunshine" "$STAGE/usr/share" "$STAGE/usr/lib/udev/rules.d" "$STAGE/usr/lib/modules-load.d"
    cp "$SUN/usr/bin/sunshine" "$APP/sunshine/sunshine"
    cp -r "$SUN/usr/share/sunshine" "$STAGE/usr/share/sunshine"
    cp "$SUN/usr/lib/udev/rules.d/60-sunshine.rules" "$STAGE/usr/lib/udev/rules.d/"
    cp "$SUN/usr/lib/modules-load.d/60-sunshine.conf" "$STAGE/usr/lib/modules-load.d/"
    SUNSHINE_DEPENDS="$(dpkg-deb -f "$SUNSHINE_DEB" Depends), libcap2-bin"
    rm -rf "$SUN"
else
    echo "Note: $SUNSHINE_DEB not found, the package will not be able to accept connections" >&2
fi

# ---------------------------------------------------------------------------
# Launcher, desktop entry, icon, docs
# ---------------------------------------------------------------------------
mkdir -p "$STAGE/usr/bin" "$STAGE/usr/share/applications" \
         "$STAGE/usr/share/icons/hicolor/256x256/apps" "$STAGE/usr/share/doc/$PKG"
ln -s /opt/boxolight/boxolight "$STAGE/usr/bin/boxolight"

cat > "$STAGE/usr/share/applications/com.boxolith.BoxoLight.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=BoxoLight
GenericName=Remote Desktop
Comment=Remote desktop: connect to another computer or let others connect to this one
Comment[ru]=Удалённый рабочий стол: подключение к другому компьютеру и доступ к этому
Exec=boxolight
Icon=boxolight
Terminal=false
Categories=Network;RemoteAccess;
Keywords=remote;desktop;stream;anydesk;
StartupWMClass=com.boxolith.BoxoLight
EOF

# The source icon is not square; fit it into 256x256 if Pillow is around
ICON="$STAGE/usr/share/icons/hicolor/256x256/apps/boxolight.png"
if ! python3 -I - "$ROOT/app/res/boxolith.png" "$ICON" 2>/dev/null <<'EOF'
import sys
from PIL import Image
src = Image.open(sys.argv[1]).convert("RGBA")
src.thumbnail((256, 256), Image.LANCZOS)
out = Image.new("RGBA", (256, 256), (0, 0, 0, 0))
out.paste(src, ((256 - src.width) // 2, (256 - src.height) // 2))
out.save(sys.argv[2], optimize=True)
EOF
then
    echo "Note: python3 with Pillow not found, the icon is installed unscaled"
    cp "$ROOT/app/res/boxolith.png" "$ICON"
fi

cp "$ROOT/LICENSE" "$STAGE/usr/share/doc/$PKG/copyright"

# ---------------------------------------------------------------------------
# Depends: the distribution package of every library that is not bundled
# ---------------------------------------------------------------------------
# For libraries that are neither installed on the build machine nor part of the
# downloaded sysroot packages (Ubuntu 26.04 names)
fallback_pkg() {
    case "$1" in
        libxcb-cursor.so.0) echo libxcb-cursor0 ;;
        libxcb-icccm.so.4) echo libxcb-icccm4 ;;
        libxcb-image.so.0) echo libxcb-image0 ;;
        libxcb-keysyms.so.1) echo libxcb-keysyms1 ;;
        libxcb-render-util.so.0) echo libxcb-render-util0 ;;
        libxcb-xkb.so.1) echo libxcb-xkb1 ;;
        libxcb-shape.so.0) echo libxcb-shape0 ;;
        libxcb-xinput.so.0) echo libxcb-xinput0 ;;
        libxkbcommon-x11.so.0) echo libxkbcommon-x11-0 ;;
        libSDL2_ttf-2.0.so.0) echo libsdl2-ttf-2.0-0 ;;
        libva-wayland.so.2) echo libva-wayland2 ;;
    esac
}

# soname -> package index of the downloaded sysroot packages
INDEX="$DEBS/.soname-index"
if [ -d "$DEBS" ] && { [ ! -f "$INDEX" ] || [ -n "$(find "$DEBS" -name '*.deb' -newer "$INDEX" | head -1)" ]; }; then
    for deb in "$DEBS"/*.deb; do
        name=$(basename "$deb"); name=${name%%_*}
        dpkg-deb -c "$deb" | awk -v p="$name" '{ n = split($6, a, "/"); if (a[n] ~ /\.so(\.|$)/) print a[n], p }'
    done | sort -u > "$INDEX"
fi

pkg_for() {
    local so="$1" path pkg
    path=$(/sbin/ldconfig -p 2>/dev/null | awk -v s="$so" '$1 == s && /x86-64/ { print $NF; exit }')
    if [ -n "$path" ]; then
        for cand in "$path" "/usr$path" "$(readlink -f "$path")"; do
            pkg=$(dpkg -S "$cand" 2>/dev/null | head -1 | cut -d: -f1)
            [ -n "$pkg" ] && { echo "$pkg"; return; }
        done
    fi
    if [ -f "$INDEX" ]; then
        # Prefer the runtime package over a -dev one
        pkg=$(awk -v s="$so" '$1 == s { print $2 }' "$INDEX" | grep -v -- '-dev$' | head -1)
        [ -n "$pkg" ] && { echo "$pkg"; return; }
    fi
    fallback_pkg "$so"
}

SCAN=$(elf_files "$APP" | grep -v "^$APP/sunshine/" || true)
SONAMES=$(for elf in $SCAN; do needed "$elf"; done | sort -u)
DEPENDS=""
UNRESOLVED=""
for so in $SONAMES; do
    [ -e "$APP/lib/$so" ] && continue
    pkg=$(pkg_for "$so")
    if [ -z "$pkg" ]; then
        UNRESOLVED="$UNRESOLVED $so"
    else
        DEPENDS="$DEPENDS $pkg"
    fi
done
if [ -n "$UNRESOLVED" ]; then
    echo "No package found for:$UNRESOLVED" >&2
    echo "Add them to fallback_pkg() in $0" >&2
    exit 1
fi

# The client is built against the sysroot's glibc, the bundled Qt is far less demanding
GLIBC_MIN=$(readelf -V "$APP/boxolight" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1 | cut -d_ -f2)
DEPENDS=$(for p in $DEPENDS $EXTRA_DEPENDS; do
    if [ "$p" = libc6 ] && [ -n "$GLIBC_MIN" ]; then echo "libc6 (>= $GLIBC_MIN)"; else echo "$p"; fi
done | sort -u | paste -sd, | sed 's/,/, /g')
[ -n "$SUNSHINE_DEPENDS" ] && DEPENDS="$DEPENDS, $SUNSHINE_DEPENDS"

# ---------------------------------------------------------------------------
# Control files
# ---------------------------------------------------------------------------
find "$STAGE" -type d -exec chmod 755 {} +
find "$STAGE" -type f -exec chmod go-w {} +
find "$APP" -type f -name '*.so*' -exec chmod 644 {} +
chmod 755 "$APP/boxolight"
[ -f "$APP/sunshine/sunshine" ] && chmod 755 "$APP/sunshine/sunshine"

{
    echo "Package: $PKG"
    # The epoch puts 1.x above the 6.2.0-boxolightN builds made before the project got its own versions
    echo "Version: 1:$VERSION"
    echo "Architecture: $ARCH"
    echo "Maintainer: ${BOXO_DEB_MAINTAINER:-Boxolith <info@boxolith.com>}"
    echo "Installed-Size: $(du -sk --exclude=DEBIAN "$STAGE" | cut -f1)"
    # fuse3: files copied on the other computer are pasted through it
    echo "Depends: $DEPENDS, fuse3"
    if [ -n "$SUNSHINE_DEPENDS" ]; then
        echo "Conflicts: sunshine"
        echo "Replaces: sunshine"
    else
        echo "Recommends: sunshine"
    fi
    echo "Section: net"
    echo "Priority: optional"
    echo "Homepage: https://boxolith.com"
    echo "Description: BoxoLight remote desktop"
    echo " BoxoLight connects to another computer and streams its desktop with low"
    echo " latency, and lets other computers connect to this one. It is based on"
    echo " Moonlight and Sunshine and bundles its own Qt $QT_VER runtime."
} > "$STAGE/DEBIAN/control"

# Must not be able to fail: a broken postinst leaves the package half-configured
cat > "$STAGE/DEBIAN/postinst" <<'EOF'
#!/bin/sh
# Refresh the desktop entry and icon caches; never fail because of it
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor >/dev/null 2>&1 || true
fi

# The host engine: screen capture and virtual input devices
ENGINE=/opt/boxolight/sunshine/sunshine
if [ -x "$ENGINE" ]; then
    modprobe uhid >/dev/null 2>&1 || true
    if command -v setcap >/dev/null 2>&1; then
        setcap cap_sys_admin,cap_sys_nice+p "$ENGINE" >/dev/null 2>&1 || true
    fi
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules >/dev/null 2>&1 || true
        udevadm trigger --property-match=DEVNAME=/dev/uinput >/dev/null 2>&1 || true
        udevadm trigger --property-match=DEVNAME=/dev/uhid >/dev/null 2>&1 || true
        udevadm trigger --subsystem-match=hidraw >/dev/null 2>&1 || true
        udevadm trigger --subsystem-match=input >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF
cat > "$STAGE/DEBIAN/postrm" <<'EOF'
#!/bin/sh
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 755 "$STAGE/DEBIAN/postinst" "$STAGE/DEBIAN/postrm"

(cd "$STAGE" && find . -path ./DEBIAN -prune -o -type f -printf '%P\0' | sort -z | xargs -0 md5sum) > "$STAGE/DEBIAN/md5sums"
chmod 644 "$STAGE/DEBIAN/control" "$STAGE/DEBIAN/md5sums"

rm -f "$OUT"
dpkg-deb --root-owner-group --build "$STAGE" "$OUT"

echo
dpkg-deb -I "$OUT"
ls -lh "$OUT"
