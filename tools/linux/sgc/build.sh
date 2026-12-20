#!/bin/bash
# Build libsgc (foundation/lib/sgc, the 2D command builder over /dev/sgc) for SRC32
# Linux as a static library for the musl port, and sgctest. Run on Linux.
#
#   OUT      output directory                          (default ~/libsgc-src32)
#   KHDR     kernel headers (make headers_install)     (default ~/linux-src32-build/usr/include)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
OUT=${OUT:-$HOME/libsgc-src32}
KHDR=${KHDR:-$HOME/linux-src32-build/usr/include}
CC=$here/../musl/src32-cc
LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
mkdir -p "$OUT/obj"
flags=(-O2 -w -I "$here/../fnd/shim" -I "$repo/foundation/include" -I "$KHDR")
for f in "$repo/foundation/lib/sgc/sgc.c" "$here/../fnd/fnd_linux.c" "$here/sgctest.c"; do
  "$CC" -c "${flags[@]}" "$f" -o "$OUT/obj/$(basename "${f%.c}").o"
done
rm -f "$OUT/libsgc.a"
"$LLVM_BIN/llvm-ar" rcs "$OUT/libsgc.a" "$OUT/obj/sgc.o" "$OUT/obj/fnd_linux.o"
"$CC" "$OUT/obj/sgctest.o" "$OUT/libsgc.a" -o "$OUT/sgctest"
ls -l "$OUT/libsgc.a" "$OUT/sgctest"
