#!/bin/bash
# Cross-builds Motif 2.3.8 (libXm, libMrm, libUil) as static libraries into $PREFIX.
# Run after build-deps.sh. The host tools of the Motif build (wml, makestrs, ...) are
# built with the host compiler.
set -eu
. "$(dirname "$0")/env.sh"
B=$X11_ROOT/build/motif
rm -rf "$B"; mkdir -p "$B"; cd "$B"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" \
CFLAGS="-O2 -w -include string.h -include stdlib.h -Wno-incompatible-function-pointer-types -I$PREFIX/include -I$KHDR" LDFLAGS="-L$PREFIX/lib" CC_FOR_BUILD=gcc CPP="$SRC32_CC -E" \
ac_cv_func_setpgrp_void=yes ac_cv_func_memcmp_working=yes ac_cv_file__usr_X_include_X11_X_h=no ac_cv_file__usr_X11R6_include_X11_X_h=no \
"$X11_ROOT/src/motif-2.3.8/configure" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl \
  --prefix="$PREFIX" --enable-static --disable-shared --disable-printing --disable-xft --disable-jpeg \
  --disable-png x_includes="$PREFIX/include" x_libraries="$PREFIX/lib" > configure.log 2>&1 \
  || { tail -20 configure.log; exit 1; }
# the build runs makestrs: it must be a host program
make -C config/util CC="gcc -std=gnu89 -w" CFLAGS=-O1 LDFLAGS= > make-util.log 2>&1 || { tail -20 make-util.log; exit 1; }
for d in ${MOTIF_DIRS:-lib/Xm lib/Mrm}; do
  make -C "$d" -j1 > "make-${d//\//_}.log" 2>&1 || { tail -40 "make-${d//\//_}.log"; exit 1; }
  make -C "$d" install > "install-${d//\//_}.log" 2>&1 || { tail -20 "install-${d//\//_}.log"; exit 1; }
done
# mwm, the Motif window manager
make -C clients/mwm -j4 LIBS="-L$PREFIX/lib -lXm -lXpm -lXmu -lXt -lSM -lICE -lXext -lX11 -lxcb -lXau" \
  > make-mwm.log 2>&1 || { tail -30 make-mwm.log; exit 1; }
mkdir -p "$X11_ROOT/clients"; cp clients/mwm/mwm "$X11_ROOT/clients/mwm"
ls -l "$PREFIX"/lib/libXm.a "$PREFIX"/lib/libMrm.a "$PREFIX"/lib/libUil.a 2>&1
