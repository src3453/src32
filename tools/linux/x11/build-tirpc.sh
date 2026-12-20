#!/bin/bash
# Cross-builds libtirpc 1.3.4 (static) into $PREFIX: ONC RPC for ToolTalk. No GSS, no IPv6 name lookup extras.
set -eu
. "$(dirname "$0")/env.sh"
B=$X11_ROOT/build/tirpc; rm -rf "$B"; mkdir -p "$B"; cd "$B"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" CFLAGS="-O2 -w -include string.h -include stdlib.h -include unistd.h -I$PREFIX/include -I$KHDR" \
"$X11_ROOT/src/libtirpc-1.3.4/configure" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl --prefix="$PREFIX" \
  --disable-shared --enable-static --disable-gssapi --disable-ipv6 > configure.log 2>&1 || { tail -15 configure.log; exit 1; }
# musl has no sys/queue.h: the glibc/BSD one goes into $PREFIX/include/sys (done by fetch.sh)
make -j4 -C src > make.log 2>&1 || { grep -m8 "error" make.log; exit 1; }
make -C src install > install.log 2>&1; make -C tirpc install-data > /dev/null 2>&1 || make install-data >> install.log 2>&1 || true; make install-pkgconfigDATA >> install.log 2>&1 || true
ls -l "$PREFIX/lib/libtirpc.a"
