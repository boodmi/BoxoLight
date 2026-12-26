#!/bin/bash
# BoxoLight: build the native Linux x86_64 client without a system compiler.
#
# Uses the clang from llvm-mingw (it can target Linux too) against a sysroot
# that is assembled from Ubuntu -dev packages with `apt-get download` + `dpkg -x`,
# so neither root nor any installed build dependency is needed.
#
# Expects in the toolchain dir ($BOXO_TOOLCHAIN, default .toolchain/):
#   llvm-mingw/               https://github.com/mstorsjo/llvm-mingw (x86_64 host)
#   qt/<ver>/gcc_64           Qt for Linux (aqtinstall)
# Creates there:
#   linux-debs/               downloaded .deb files
#   linux-sysroot/            the extracted sysroot (+ hosttools/: pkgconf, patchelf)
#
# Usage: scripts/build-linux.sh [make args]
#   BOXO_REBUILD_SYSROOT=1    throw the sysroot away and extract it again
set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${BOXO_TOOLCHAIN:-$ROOT/.toolchain}"
QT_VER="${QT_VER:-6.11.3}"
QT="$TC/qt/$QT_VER/gcc_64"
SYSROOT="$TC/linux-sysroot"
DEBS="$TC/linux-debs"
BUILD="$ROOT/build/linux"
TRIPLE=x86_64-linux-gnu
GCC_VER="${GCC_VER:-15}"
MAKE="${MAKE:-$(command -v make || echo "$TC/sysroot/usr/bin/make")}"

# Everything the build needs, by Ubuntu 26.04 package name: the -dev packages of our
# dependencies, the -dev packages their .pc files require, and the runtime libraries
# that the .so symlinks of those point to.
SYSROOT_PACKAGES="
    libc6 libc6-dev linux-libc-dev libgcc-s1 libgcc-$GCC_VER-dev libstdc++6 libstdc++-$GCC_VER-dev
    libatomic1 libgomp1 libitm1 libquadmath0 libasan8 liblsan0 libtsan2 libubsan1 libhwasan0
    zlib1g zlib1g-dev libbz2-1.0 libbz2-dev libbrotli1 libbrotli-dev libffi8 libffi-dev
    libexpat1 libexpat1-dev libssl3t64 libssl-dev libopus0 libopus-dev
    libsdl2-2.0-0 libsdl2-classic libsdl2-dev libsdl2-ttf-2.0-0 libsdl2-ttf-dev
    libfreetype6 libfreetype-dev libpng16-16t64 libpng-dev
    libharfbuzz0b libharfbuzz-dev libharfbuzz-cairo0 libharfbuzz-gobject0 libharfbuzz-icu0 libharfbuzz-subset0
    libgraphite2-3 libgraphite2-dev libicu78 libicu-dev
    libglib2.0-0t64 libglib2.0-dev libgio-2.0-dev libpcre2-8-0 libpcre2-16-0 libpcre2-32-0 libpcre2-posix3 libpcre2-dev
    libmount1 libmount-dev libblkid1 libblkid-dev libselinux1 libselinux-dev libsepol2 libsepol-dev
    libsysprof-capture-4-dev libuuid1 uuid-dev
    libavcodec62 libavcodec-dev libavutil60 libavutil-dev libswscale9 libswscale-dev libswresample6 libswresample-dev
    libavformat62 libavformat-dev
    libva2 libva-drm2 libva-glx2 libva-wayland2 libva-x11-2 libva-dev libvdpau1 libvdpau-dev
    libdrm2 libdrm-amdgpu1 libdrm-intel1 libdrm-nouveau2 libdrm-radeon1 libdrm-freedreno1 libdrm-dev
    libpciaccess0 libpciaccess-dev
    libplacebo360 libplacebo-dev liblcms2-2 liblcms2-dev libxxhash0 libxxhash-dev libvulkan1 libvulkan-dev
    libwayland-client0 libwayland-cursor0 libwayland-egl1 libwayland-server0 libwayland-dev
    libegl1 libegl-dev libgl1 libgl-dev libglx0 libglx-dev libgles1 libgles2 libgles-dev libgbm1 libgbm-dev
    libx11-6 libx11-dev libxau6 libxau-dev libxcb1 libxcb1-dev libxdmcp6 libxdmcp-dev x11proto-dev xtrans-dev
    libxext6 libxext-dev libxfixes3 libxfixes-dev libxi6 libxi-dev libxcursor1 libxcursor-dev
    libxinerama1 libxinerama-dev libxrandr2 libxrandr-dev libxrender1 libxrender-dev
    libxss1 libxss-dev x11proto-scrnsaver-dev libxt6t64 libxt-dev libxv1 libxv-dev libxxf86vm1 libxxf86vm-dev
    libice6 libice-dev libsm6 libsm-dev libxkbcommon0 libxkbcommon-dev
    libasound2t64 libasound2-dev libpulse0 libpulse-mainloop-glib0 libpulse-dev
    libsamplerate0 libsamplerate0-dev libsndio7.0 libsndio-dev libdbus-1-3 libdbus-1-dev
    libdecor-0-0 libdecor-0-dev libibus-1.0-5 libibus-1.0-dev
    libudev1 libudev-dev libsystemd0 libsystemd-dev
"
# Tools that run on the build machine (kept apart from the target libraries)
HOSTTOOL_PACKAGES="pkgconf-bin libpkgconf7 patchelf"

for need in "$TC/llvm-mingw/bin/clang" "$QT/bin/qmake" "$MAKE"; do
    [ -x "$need" ] || { echo "Missing $need (see README.md for the toolchain layout)" >&2; exit 1; }
done

# ---------------------------------------------------------------------------
# Sysroot
# ---------------------------------------------------------------------------
[ -n "$BOXO_REBUILD_SYSROOT" ] && rm -rf "$SYSROOT"
if [ ! -f "$SYSROOT/.complete" ]; then
    echo "== Creating the Linux sysroot in $SYSROOT"
    rm -rf "$SYSROOT"
    mkdir -p "$DEBS" "$SYSROOT/hosttools"

    fetch() {
        # apt-get download skips files that are already in the current directory
        (cd "$DEBS" && apt-get download "$@")
    }
    # shellcheck disable=SC2086
    fetch $SYSROOT_PACKAGES $HOSTTOOL_PACKAGES

    newest_deb() {
        # The newest downloaded version of package $1
        ls -t "$DEBS/$1"_*.deb 2>/dev/null | head -1
    }
    for pkg in $SYSROOT_PACKAGES; do
        deb=$(newest_deb "$pkg")
        [ -n "$deb" ] || { echo "Package $pkg was not downloaded" >&2; exit 1; }
        dpkg-deb -x "$deb" "$SYSROOT"
    done
    for pkg in $HOSTTOOL_PACKAGES; do
        dpkg-deb -x "$(newest_deb "$pkg")" "$SYSROOT/hosttools"
    done

    # Merged /usr, as the linker scripts (libc.so, libm.so) use /lib/... paths
    for d in lib lib64 bin sbin; do
        [ -e "$SYSROOT/$d" ] || ln -s "usr/$d" "$SYSROOT/$d"
    done
    mkdir -p "$SYSROOT/usr/lib64"

    # Absolute symlinks would escape from the sysroot
    find "$SYSROOT" -path "$SYSROOT/hosttools" -prune -o -type l -lname '/*' -print | while read -r link; do
        target=$(readlink "$link")
        ln -sfn "$(realpath -m --relative-to="$(dirname "$link")" "$SYSROOT$target")" "$link"
    done

    touch "$SYSROOT/.complete"
fi

# ---------------------------------------------------------------------------
# Compiler and pkg-config wrappers
# ---------------------------------------------------------------------------
# qmake runs its compile tests (EGL, Steam Link) with the mkspec's plain compiler
# names, so the target and sysroot flags live in wrappers that are first in PATH.
TOOLS="$BUILD/tools"
mkdir -p "$TOOLS"

for cc in clang clang++; do
    cat > "$TOOLS/$cc" <<WRAP
#!/bin/sh
exec "$TC/llvm-mingw/bin/$cc" --target=$TRIPLE --sysroot="$SYSROOT" \\
    -fuse-ld=lld -rtlib=libgcc -unwindlib=libgcc -stdlib=libstdc++ \\
    -Qunused-arguments "\$@"
WRAP
    chmod +x "$TOOLS/$cc"
done

HOSTLIB="$SYSROOT/hosttools/usr/lib/$TRIPLE"
cat > "$TOOLS/pkg-config" <<WRAP
#!/bin/sh
export PKG_CONFIG_SYSROOT_DIR="$SYSROOT"
export PKG_CONFIG_LIBDIR="$SYSROOT/usr/lib/$TRIPLE/pkgconfig:$SYSROOT/usr/lib/pkgconfig:$SYSROOT/usr/share/pkgconfig"
unset PKG_CONFIG_PATH
LD_LIBRARY_PATH="$HOSTLIB" exec "$SYSROOT/hosttools/usr/bin/pkgconf" "\$@"
WRAP
chmod +x "$TOOLS/pkg-config"

# qmake's compile tests call a plain `make`
command -v make >/dev/null || ln -sf "$MAKE" "$TOOLS/make"

export PATH="$TOOLS:$TC/llvm-mingw/bin:$PATH"
export PKG_CONFIG="$TOOLS/pkg-config"

# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
# The version number is baked into the Makefile of app/ as a define, and
# neither qmake nor make notices that app/version.txt has changed: without
# this the program keeps calling itself by the old number.
if [ -f "$BUILD/app/Makefile" ] && [ "$ROOT/app/version.txt" -nt "$BUILD/app/Makefile" ]; then
    rm -f "$BUILD"/app/Makefile*
    touch "$ROOT/app/main.cpp" "$ROOT/app/host/boxoupdater.cpp" \
          "$ROOT/app/backend/systemproperties.cpp" "$ROOT/app/backend/autoupdatechecker.cpp"
fi

cd "$BUILD"
# shellcheck disable=SC2086
"$QT/bin/qmake" -spec linux-clang "$ROOT/moonlight-qt.pro" \
    CONFIG+=release CONFIG-=debug_and_release CONFIG-=force_debug_info \
    QMAKE_AR="llvm-ar cqs" QMAKE_STRIP=llvm-strip QMAKE_OBJCOPY=llvm-objcopy \
    "QMAKE_INCDIR_OPENGL=$SYSROOT/usr/include" "QMAKE_INCDIR_EGL=$SYSROOT/usr/include" \
    "QMAKE_INCDIR_VULKAN=$SYSROOT/usr/include" \
    $BOXO_QMAKE_ARGS
"$MAKE" -j"$(nproc)" "$@"

echo "Built $BUILD/app/boxolight"
