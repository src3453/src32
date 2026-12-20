#!/bin/bash
# Cross-builds CDE 2.5.2 (work in progress; see memory/2026-12-21-linux-cde.md).
# Needs build-deps.sh and build-motif.sh first, and the host autotools in $X11_ROOT/host/bin.
set -eu
. "$(dirname "$0")/env.sh"
export PATH="$X11_ROOT/host/bin:$PATH"
S=$X11_ROOT/src/cdeX/cde-2.5.2
B=$X11_ROOT/build/cde
[ -f "$S/configure" ] || (cd "$S" && ./autogen.sh >/dev/null 2>&1)
mkdir -p "$B"; cd "$B"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" \
CFLAGS="-O2 -w -include string.h -include stdlib.h -include unistd.h -Wno-incompatible-function-pointer-types -I$PREFIX/include -I$KHDR" \
LIBS="-lXext -lX11 -lxcb -lXau -lXdmcp" CXXFLAGS="-O2 -w" LDFLAGS="-L$PREFIX/lib" CC_FOR_BUILD=gcc CPP="$SRC32_CC -E" \
"$S/configure" ac_cv_prog_BDFTOPCF=true ac_cv_prog_MKFONTDIR=true ac_cv_prog_ONSGMLS=true ac_cv_prog_SESSREG=/usr/bin/sessreg ac_cv_c_undeclared_builtin_options="none needed" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl --prefix=/usr/dt \
  --enable-static --disable-shared x_includes="$PREFIX/include" x_libraries="$PREFIX/lib" \
  --with-tcl=$PREFIX/lib KSH=/bin/ksh93 XRDB=/usr/bin/xrdb PERL=/usr/bin/perl > configure.log 2>&1 || { tail -15 configure.log; exit 1; }
tail -5 configure.log
