#!/bin/bash
# Builds Xsgc: xorg-server's kdrive with the SGC driver of ddx/sgc/ in place of Xephyr,
# static, for the musl port. Run build-deps.sh first.
#   build-xserver.sh [setup|build]       (default: both)
set -eu
. "$(dirname "$0")/env.sh"
write_cross_file
S=$X11_ROOT/xserver-src      # patched copy of the release, so $X11_ROOT/src stays pristine
B=$X11_ROOT/build/xserver

if [ ! -d "$S" ] || [ "${1:-}" = setup ]; then
  rm -rf "$S"; cp -r "$X11_ROOT/src/xorg-server-21.1.15" "$S"
  cp -r "$here_x11/ddx/sgc" "$S/hw/kdrive/sgc"
  # kdrive builds what the "xephyr" option asks for; ours replaces Xephyr.
  sed -i "s/subdir('ephyr')/subdir('sgc')/" "$S/hw/kdrive/meson.build"
  for p in "$here_x11"/patches/*.patch; do [ -f "$p" ] && (cd "$S" && patch -p1 < "$p"); done
  rm -rf "$B"
fi

# the driver's files are copied in on every run (ninja rebuilds what changed)
mkdir -p "$S/hw/kdrive/sgc"
for f in "$here_x11"/ddx/sgc/*; do cmp -s "$f" "$S/hw/kdrive/sgc/$(basename "$f")" || cp "$f" "$S/hw/kdrive/sgc/"; done

if [ ! -f "$B/build.ninja" ]; then
  $MESON setup "$B" "$S" --prefix="$PREFIX" --libdir=lib --cross-file "$X11_ROOT/src32.cross" \
    -Dxorg=false -Dxephyr=true -Dxvfb=false -Dxnest=false -Dxwin=false -Dglamor=false -Dglx=false \
    -Dxdmcp=false -Dxdm-auth-1=false -Dsecure-rpc=false -Dipv6=false -Dudev=false -Dudev_kms=false \
    -Dhal=false -Dsystemd_logind=false -Dpciaccess=false -Ddri1=false -Ddri2=false -Ddri3=false -Ddrm=false \
    -Dxinerama=false -Dxv=false -Dxvmc=false -Dxres=false -Dxselinux=false -Dxcsecurity=false \
    -Dmitshm=false -Dlisten_tcp=false -Dlisten_unix=true -Dlisten_local=true -Dinput_thread=false \
    -Dxf86bigfont=false -Dint10=false -Dvgahw=false -Ddpms=true -Dscreensaver=true -Dxace=true \
    -Dsuid_wrapper=false -Ddocs=false -Ddevel-docs=false -Ddocs-pdf=false -Dxf86-input-inputtest=false \
    -Dlibunwind=false -Dsha1=libsha1 -Dagp=false -Ddga=false \
    -Dxkb_dir=/usr/share/X11/xkb -Dxkb_output_dir=/tmp -Dxkb_bin_dir=/bin \
    -Ddefault_font_path=/usr/share/fonts/X11/misc,/usr/share/fonts/X11/cursor \
    -Dbuilder_string=src32 2>&1 | tee "$X11_ROOT/build/xserver.setup.log" | tail -${SETUP_TAIL:-25}
fi
[ "${1:-}" = setup ] && exit 0
ninja -C "$B" 2>&1 | tail -${BUILD_TAIL:-40}
