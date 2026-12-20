#!/bin/bash
# Cross-builds the libraries of the X11 port (xorgproto, xtrans, libXau, libxcb, libX11,
# libxkbfile, libfontenc, libXfont2, pixman, zlib) as static libraries for the musl port
# into $PREFIX. Run on Linux/WSL after build-musl.sh; fetch.sh must have run.
#   build-deps.sh [package ...]     (default: all, in dependency order)
set -eu
. "$(dirname "$0")/env.sh"
write_cross_file
cd "$X11_ROOT/src"

# autotools cross build. "armeb" is only there so that configure knows it is
# cross compiling; every test is a compile or link test (no program runs).
at() { # name [configure args...]
  local n=$1; shift
  rm -rf "$X11_ROOT/build/$n"; mkdir -p "$X11_ROOT/build/$n"; cd "$X11_ROOT/build/$n"
  CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$here_x11/ranlib" STRIP="$LLVM_BIN/llvm-strip" \
  CFLAGS="-O2 -w -I$PREFIX/include -I$KHDR" LDFLAGS="-L$PREFIX/lib" \
  CC_FOR_BUILD=gcc CFLAGS_FOR_BUILD=-O1 \
  "$X11_ROOT/src/$n/configure" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl \
    --prefix="$PREFIX" --enable-static --disable-shared --disable-docs --disable-specs xorg_cv_malloc0_returns_null=no "$@" >configure.log 2>&1 \
    || { tail -30 configure.log; exit 1; }
  # AT_DIRS: only these subdirectories (libXpm's sxpm needs gettext tools)
  if [ -n "${AT_DIRS:-}" ]; then
    for d in $AT_DIRS; do
      make -C $d -j4 >make.log 2>&1 || { tail -40 make.log; exit 1; }
      make -C $d install >install.log 2>&1 || { tail -20 install.log; exit 1; }
    done
    make install-pkgconfigDATA >>install.log 2>&1 || true
  else
    make -j4 >make.log 2>&1 || { tail -40 make.log; exit 1; }
    make install >install.log 2>&1 || { tail -20 install.log; exit 1; }
  fi
  cd "$X11_ROOT/src"
}
mes() { # name [meson args...]
  local n=$1; shift
  rm -rf "$X11_ROOT/build/$n"
  $MESON setup "$X11_ROOT/build/$n" "$X11_ROOT/src/$n" --prefix="$PREFIX" --libdir=lib \
    --cross-file "$X11_ROOT/src32.cross" "$@" >"$X11_ROOT/build/$n.setup.log" 2>&1 \
    || { tail -30 "$X11_ROOT/build/$n.setup.log"; exit 1; }
  ninja -C "$X11_ROOT/build/$n" install >"$X11_ROOT/build/$n.log" 2>&1 || { tail -40 "$X11_ROOT/build/$n.log"; exit 1; }
}

pkgs=("$@"); [ ${#pkgs[@]} = 0 ] && pkgs=(xorgproto xtrans libXau xcb-proto libxcb libX11 libxkbfile zlib libfontenc libXfont2 pixman libsha1 xkbcomp libXScrnSaver jpeg libXfixes libXrender libXinerama libXdmcp xbitmaps libXext libICE libSM libXt libXmu libXpm)
for p in "${pkgs[@]}"; do
  echo "== $p"
  case $p in
    xorgproto) mes xorgproto-2024.1 ;;
    xtrans)    at xtrans-1.5.2 ;;
    libXau)    at libXau-1.0.11 ;;
    xcb-proto) at xcb-proto-1.17.0 ;;
    libxcb)    at libxcb-1.17.0 --disable-devel-docs --without-doxygen ;;
    libX11)    at libX11-1.8.10 --disable-xf86bigfont --disable-malloc0returnsnull --disable-loadable-i18n ;;
    libxkbfile) at libxkbfile-1.1.3 ;;
    libfontenc) at libfontenc-1.1.8 ;;
    zlib)      # not autotools: its own configure
      rm -rf "$X11_ROOT/build/zlib"; cp -r "$X11_ROOT/src/zlib-1.3.1" "$X11_ROOT/build/zlib"; cd "$X11_ROOT/build/zlib"
      CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$here_x11/ranlib" CFLAGS="-O2 -w" ./configure --prefix="$PREFIX" --static >/dev/null
      make -j4 libz.a >/dev/null && make install >/dev/null; cd "$X11_ROOT/src" ;;
    libXfont2) at libXfont2-2.0.7 --disable-freetype --without-bzip2 ;;
    xkbcomp)   at xkbcomp-1.4.7 LIBS="-lxcb -lXau" ;;
    libXrender) at libXrender-0.9.11 ;;
    libXinerama) at libXinerama-1.1.5 ;;
    libXdmcp)  at libXdmcp-1.1.5 ;;
    libXfixes) at libXfixes-6.0.1 ;;
    jpeg)      at jpeg-9f ;;
    libXScrnSaver) at libXScrnSaver-1.2.4 ;;
    xbitmaps)  at xbitmaps-1.1.3 ;;
    libXext)   at libXext-1.3.6 ;;
    libICE)    at libICE-1.1.1 ;;
    libSM)     at libSM-1.2.4 --without-libuuid ;;
    libXt)     at libXt-1.3.0 ;;
    libXmu)    at libXmu-1.2.1 ;;
    libXpm)    AT_DIRS="src include" at libXpm-3.5.17 ;;
    libsha1)   # a tiny SHA-1 for xorg-server (os/xsha1.c); there is none in musl
      mkdir -p "$PREFIX/include" "$PREFIX/lib/pkgconfig"
      "$SRC32_CC" -O2 -c "$here_x11/libsha1/sha1.c" -o "$X11_ROOT/build/sha1.o"
      "$LLVM_BIN/llvm-ar" rcs "$PREFIX/lib/libsha1.a" "$X11_ROOT/build/sha1.o"
      cp "$here_x11/libsha1/libsha1.h" "$PREFIX/include/"
      printf 'Name: libsha1\nDescription: SHA-1\nVersion: 1.0\nLibs: -L%s/lib -lsha1\nCflags: -I%s/include\n' "$PREFIX" "$PREFIX" > "$PREFIX/lib/pkgconfig/libsha1.pc" ;;
    pixman)    mes pixman-0.43.4 -Dtests=disabled -Ddemos=disabled -Dgtk=disabled -Dlibpng=disabled -Dopenmp=disabled \
                 -Dmmx=disabled -Dsse2=disabled -Dssse3=disabled -Dvmx=disabled -Darm-simd=disabled -Dneon=disabled \
                 -Da64-neon=disabled -Dmips-dspr2=disabled -Dloongson-mmi=disabled -Dgnu-inline-asm=disabled \
                 -Dtimers=false -Dgnuplot=false ;;
    *) echo "unknown package $p" >&2; exit 1 ;;
  esac
done
