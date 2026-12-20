#!/bin/bash
# Cross-builds Tcl 8.6 as a static libtcl8.6.a (+ tclConfig.sh) into $PREFIX; CDE's configure wants it.
# The cross configure misdetects several libc features, so the wrong -D flags are removed from the Makefile.
set -eu
. "$(dirname "$0")/env.sh"
B=$X11_ROOT/build/tcl; rm -rf "$B"; mkdir -p "$B"; cd "$B"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" CFLAGS="-O2 -w -include string.h -include stdlib.h -I$KHDR" \
"$X11_ROOT/src/tcl8.6.14/unix/configure" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl \
  --prefix="$PREFIX" --disable-shared --disable-load --disable-threads --enable-symbols=no \
  tcl_cv_strstr_unbroken=ok tcl_cv_strtod_buggy=ok tcl_cv_strtoul_unbroken=ok > configure.log 2>&1
sed -i 's/-DNO_STRERROR=1//; s/-DNO_GETWD=1//; s/-DNO_REALPATH=1//; s/-DNO_MEMMOVE=1//; s/-DNO_STRING_H=1//; s/-DNO_UNION_WAIT=1//; s/^COMPAT_OBJS.*/COMPAT_OBJS = /' Makefile
make -j4 libtcl8.6.a > make.log 2>&1 || { tail -20 make.log; exit 1; }
make install-headers >/dev/null 2>&1; cp libtcl8.6.a tclConfig.sh "$PREFIX/lib/"
