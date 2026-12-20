#!/bin/bash
# Downloads and unpacks what the X11 port builds from (sources, the build tools that WSL
# lacks, and the Ubuntu packages that hold fonts and XKB data). Needs network, no root.
#   X11_ROOT  work area (default ~/xsrc32)
set -eu
. "$(dirname "$0")/env.sh"
mkdir -p "$X11_ROOT"/{dl,src,tools,debs}
cd "$X11_ROOT/dl"
X=https://www.x.org/releases/individual
get() { [ -s "$(basename "$1")" ] || curl -sfLO "$1" || { echo "cannot fetch $1" >&2; exit 1; }; }
get https://github.com/mesonbuild/meson/releases/download/1.6.1/meson-1.6.1.tar.gz
get https://github.com/ninja-build/ninja/releases/download/v1.12.1/ninja-linux.zip
get https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.xz
get "https://downloads.sourceforge.net/project/motif/Motif%202.3.8%20Source%20Code/motif-2.3.8.tar.gz"
get https://distfiles.ariadne.space/pkgconf/pkgconf-2.3.0.tar.xz
get https://www.cairographics.org/releases/pixman-0.43.4.tar.gz
get $X/xserver/xorg-server-21.1.15.tar.xz
for f in proto/xorgproto-2024.1 proto/xcb-proto-1.17.0 lib/xtrans-1.5.2 lib/libXau-1.0.11 lib/libxcb-1.17.0 \
         lib/libX11-1.8.10 lib/libxkbfile-1.1.3 lib/libfontenc-1.1.8 lib/libXfont2-2.0.7 app/xkbcomp-1.4.7 \
         lib/libXScrnSaver-1.2.4 lib/libXinerama-1.1.5 lib/libXdmcp-1.1.5 lib/libXfixes-6.0.1 data/xbitmaps-1.1.3 lib/libXext-1.3.6 lib/libICE-1.1.1 lib/libSM-1.2.4 lib/libXt-1.3.0 lib/libXmu-1.2.1 lib/libXpm-3.5.17; do
  get "$X/$f.tar.xz"
done
tar xf meson-1.6.1.tar.gz -C ../tools
unzip -qo ninja-linux.zip -d ../tools
for f in *.tar.xz *.tar.gz; do case $f in meson*) ;; *) tar xf "$f" -C ../src ;; esac; done
# pkgconf, as a host tool (this machine has no pkg-config)
if [ ! -x "$X11_ROOT/host/bin/pkg-config" ]; then
  (cd ../src/pkgconf-2.3.0 && $MESON setup b --prefix="$X11_ROOT/host" -Dtests=disabled --default-library=static --prefer-static \
     >/dev/null && ninja -C b install >/dev/null && ln -sf pkgconf "$X11_ROOT/host/bin/pkg-config")
fi
# fonts and XKB data (extracted, never installed)
cd "$X11_ROOT/debs"
apt-get download xfonts-base xkb-data x11-xkb-utils libxkbfile1 >/dev/null
mkdir -p x
for f in *.deb; do dpkg -x "$f" x; done
echo "fetched into $X11_ROOT"
# musl has no sys/queue.h (libtirpc, CDE)
mkdir -p "$X11_ROOT/prefix/include/sys"
[ -s "$X11_ROOT/prefix/include/sys/queue.h" ] || curl -sfL -o "$X11_ROOT/prefix/include/sys/queue.h" https://raw.githubusercontent.com/bminor/glibc/master/misc/sys/queue.h
