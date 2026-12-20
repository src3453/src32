#!/bin/bash
# Build libgl (OpenGL 1.1 on the VPU, foundation/lib/gl) for SRC32 Linux as a
# static library for the musl port, plus gldemo (foundation/bin/gldemo.c)
# which draws the fixed test pictures of foundation/tests/gl. Run on Linux.
#
#   OUT      output directory                          (default ~/libgl-src32)
#   KHDR     kernel headers (make headers_install)     (default ~/linux-src32-build/usr/include)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
OUT=${OUT:-$HOME/libgl-src32}
KHDR=${KHDR:-$HOME/linux-src32-build/usr/include}
CC=$here/../musl/src32-cc
LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
mkdir -p "$OUT/obj"
flags=(-O2 -w -I "$here/shim" -I "$here/../fnd/shim" -I "$repo/foundation/include" -I "$KHDR" -I "$repo/foundation/lib/gl")
objs=()
for f in gl draw tex vsi fndgl shader glsl_parse glsl_gen glsl_link; do
  "$CC" -c "${flags[@]}" "$repo/foundation/lib/gl/$f.c" -o "$OUT/obj/$f.o"; objs+=("$OUT/obj/$f.o")
done
"$CC" -c "${flags[@]}" "$here/../fnd/fnd_linux.c" -o "$OUT/obj/fnd_linux.o"; objs+=("$OUT/obj/fnd_linux.o")
rm -f "$OUT/libgl.a"
"$LLVM_BIN/llvm-ar" rcs "$OUT/libgl.a" "${objs[@]}"
# gldemo.c includes "cmd.h" from its own directory: build a copy elsewhere so the shim wins.
cp "$repo/foundation/bin/gldemo.c" "$OUT/gldemo.c"
"$CC" -c "${flags[@]}" "$OUT/gldemo.c" -o "$OUT/obj/gldemo.o"
"$CC" "$OUT/obj/gldemo.o" "$OUT/libgl.a" -lm -o "$OUT/gldemo"
ls -l "$OUT/libgl.a" "$OUT/gldemo"
