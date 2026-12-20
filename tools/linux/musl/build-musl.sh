#!/bin/bash
# Build musl libc (static) and the compiler-rt builtins for SRC32 Linux.
# Run on Linux (or in WSL). See ../README.md.
#
#   MUSL_SRC   an extracted musl 1.2.6 tree                       (required)
#   LLVM_BIN   directory of the SRC32 clang, ld.lld, llvm-ar       (default ~/llvm-src32-build/bin)
#   LLVM_SRC   the llvm-project tree, for compiler-rt/lib/builtins (default ~/llvm-src32)
#   OUT        build directory; the result is $OUT/sysroot          (default ~/musl-src32-build)
#   KERNEL     the Linux tree with arch/src32, for its UAPI headers (default ~/linux-src32)
#   KERNEL_OUT its build directory                                 (default $KERNEL-build)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
MUSL_SRC=${MUSL_SRC:?set MUSL_SRC to an extracted musl-1.2.6}
LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
LLVM_SRC=${LLVM_SRC:-$HOME/llvm-src32}
OUT=${OUT:-$HOME/musl-src32-build}
KERNEL=${KERNEL:-$HOME/linux-src32}
KERNEL_OUT=${KERNEL_OUT:-$KERNEL-build}
SYS=$OUT/sysroot

rm -rf "$OUT/musl"
mkdir -p "$OUT" "$SYS/lib"
cp -a "$MUSL_SRC" "$OUT/musl"
cp -a "$here/overlay/." "$OUT/musl/"
cd "$OUT/musl"
# configure does not know the target name
grep -q 'src32\*)' configure || sed -i 's/^riscv32\*) ARCH=riscv32 ;;/&\nsrc32*) ARCH=src32 ;;/' configure

CC="$LLVM_BIN/clang"
cflags="--target=src32 -mcpu=cpt32 -fno-pic -fno-pie"
CC="$CC" AR="$LLVM_BIN/llvm-ar" RANLIB="$LLVM_BIN/llvm-ar s" CFLAGS="$cflags" \
  ./configure --target=src32 --disable-shared --enable-static --prefix="$SYS" \
  --disable-wrapper >"$OUT/configure.log" 2>&1 || { tail -30 "$OUT/configure.log"; exit 1; }
make -j"$(nproc)" LIBCC= >"$OUT/make.log" 2>&1 || { tail -40 "$OUT/make.log"; exit 1; }
make install LIBCC= >>"$OUT/make.log" 2>&1

# <linux/*.h>, <asm/*.h> and <asm-generic/*.h> (BusyBox wants them)
make -C "$KERNEL" O="$KERNEL_OUT" ARCH=src32 LLVM="$LLVM_BIN/" HOSTCC=gcc \
  headers_install INSTALL_HDR_PATH="$SYS" >>"$OUT/make.log" 2>&1

# compiler-rt: 64-bit division, soft-float double, ... (no CMake needed)
b="$LLVM_SRC/compiler-rt/lib/builtins"
rm -rf "$OUT/rt"; mkdir -p "$OUT/rt"
for f in "$b"/*.c; do
  n=$(basename "$f" .c)
  case $n in atomic|emutls|enable_execute_stack|eprintf|gcc_personality_v0|clear_cache|cpu_model|os_version_check|trampoline_setup|int_util|crtbegin|ppc*|*tf*|*xf*|*f80*|*fp16*|*hf*|*bf*|*ti3*|*ti4*|*ti5*|*oti*|aarch64*|riscv*|i386*|divxc3|mulxc3) continue;; esac
  "$CC" $cflags -O2 -ffreestanding -fno-builtin -I"$b" -c "$f" -o "$OUT/rt/$n.o"
done
"$LLVM_BIN/llvm-ar" rcs "$SYS/lib/libclang_rt.builtins.a" "$OUT/rt"/*.o
ls -l "$SYS/lib"
