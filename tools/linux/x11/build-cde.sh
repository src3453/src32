#!/bin/bash
# Cross-builds CDE 2.5.2 (work in progress; see memory/2026-12-21-linux-cde.md).
# Needs build-deps.sh and build-motif.sh first, and the host autotools in $X11_ROOT/host/bin.
set -eu
. "$(dirname "$0")/env.sh"
export PATH="$X11_ROOT/host/bin:$PATH"
S0=$X11_ROOT/src/cdeX/cde-2.5.2
# CDE does not build out of tree (-I../lib in lib/tt), so the work copy is configured and built in place.
S=$X11_ROOT/build/cde
[ -f "$S0/configure" ] || (cd "$S0" && ./autogen.sh >/dev/null 2>&1)
if [ ! -d "$S" ]; then mkdir -p "$S"; cp -a "$S0/." "$S/"; fi
B=$S; cd "$B"
# configure.ac hard-codes the host's /usr/include/tirpc
sed -i "s|/usr/include/tirpc|$PREFIX/include/tirpc|g" "$S/configure"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" \
CFLAGS="-O2 -w -include string.h -include stdlib.h -include unistd.h -Wno-incompatible-function-pointer-types -Wno-incompatible-pointer-types -Wno-int-conversion -Wno-implicit-function-declaration -Dlinux=1 -I$PREFIX/include -I$KHDR" \
LIBS="-lXext -lX11 -lxcb -lXau -lXdmcp -ltirpc" CXX="$here_x11/../musl/src32-c++" CXXFLAGS="-O2 -w -Wno-register -Dlinux=1 -include fstream -include iostream -include string.h -include stdlib.h -include unistd.h -I$PREFIX/include -I$KHDR" LDFLAGS="-L$PREFIX/lib" CC_FOR_BUILD=gcc CPP="$SRC32_CC -E" \
"$S/configure" ac_cv_prog_BDFTOPCF=true ac_cv_prog_MKFONTDIR=true ac_cv_prog_ONSGMLS=true ac_cv_prog_SESSREG=/usr/bin/sessreg ac_cv_c_undeclared_builtin_options="none needed" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl --prefix=/usr/dt \
  --enable-static --disable-shared x_includes="$PREFIX/include" x_libraries="$PREFIX/lib" \
  --with-tcl=$PREFIX/lib KSH=/bin/ksh93 XRDB=/usr/bin/xrdb PERL=/usr/bin/perl > configure.log 2>&1 || { tail -15 configure.log; exit 1; }
tail -5 configure.log
