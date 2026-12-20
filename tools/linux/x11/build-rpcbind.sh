#!/bin/bash
# Cross-builds rpcbind 1.2.7 (static) against libtirpc: ToolTalk's ttsession registers with it. Needs
# build-tirpc.sh first and the tarball in $X11_ROOT/src (fetch.sh puts it there).
set -eu
. "$(dirname "$0")/env.sh"
B=$X11_ROOT/build/rpcbind; rm -rf "$B"; mkdir -p "$B"; cd "$B"
CC="$SRC32_CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$RANLIB_BIN" \
CFLAGS="-O2 -w -include string.h -include stdlib.h -include unistd.h -I$PREFIX/include -I$PREFIX/include/tirpc -I$KHDR" \
LDFLAGS="-L$PREFIX/lib" LIBS="-ltirpc" TIRPC_CFLAGS="-I$PREFIX/include/tirpc" TIRPC_LIBS="-L$PREFIX/lib -ltirpc" \
"$X11_ROOT/src/rpcbind-1.2.7/configure" --build=x86_64-pc-linux-gnu --host=armeb-unknown-linux-musl --prefix="$PREFIX" \
  --without-systemdsystemunitdir --disable-warmstarts --with-rpcuser=root > configure.log 2>&1 || { tail -15 configure.log; exit 1; }
make -j4 LDFLAGS="-static -L$PREFIX/lib" > make.log 2>&1 || { grep -m8 "error" make.log; exit 1; }
ls -l rpcbind
cp rpcbind "$X11_ROOT/clients/rpcbind"
