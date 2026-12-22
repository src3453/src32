#!/bin/bash
# Build the kernel image with the test program as its initramfs. Run on Linux
# (or in WSL). See README.md.
#
#   LLVM_BIN  directory of the SRC32 clang, ld.lld, llvm-* (default ~/llvm-src32-build/bin)
#   KERNEL    the Linux tree with arch/src32               (default ~/linux-src32)
#   OUT       build directory                             (default $KERNEL-build)
#   ROOTFS_LIST  a gen_init_cpio list to use as the initramfs instead of the
#                self test (see musl/build-busybox.sh); "none" builds no
#                initramfs, for a root file system on disk (make-disk.sh)
# Arguments go to make; without any, the target is Image.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
LLVM_BIN=${LLVM_BIN:-$HOME/llvm-src32-build/bin}
KERNEL=${KERNEL:-$HOME/linux-src32}
OUT=${OUT:-$KERNEL-build}
mkdir -p "$OUT/initramfs"

flags="--target=src32 -mcpu=cpt32 -O2 -Wall -ffreestanding -fno-builtin"
"$LLVM_BIN/clang" $flags -c "$here/init/crt0.S" -o "$OUT/initramfs/crt0.o"
"$LLVM_BIN/clang" $flags -c "$here/init/init.c" -o "$OUT/initramfs/init.o"
"$LLVM_BIN/ld.lld" -m elf32src32 -static -e _start "$OUT/initramfs/crt0.o" \
  "$OUT/initramfs/init.o" -o "$OUT/initramfs/init"
cat > "$OUT/initramfs/list" <<EOF
dir /dev 755 0 0
nod /dev/console 600 0 0 c 5 1
nod /dev/tty0 600 0 0 c 4 0
file /init $OUT/initramfs/init 755 0 0
file /hello.txt $here/init/hello.txt 644 0 0
EOF

mk() { make -C "$KERNEL" O="$OUT" ARCH=src32 LLVM="$LLVM_BIN/" HOSTCC=gcc HOSTCXX=g++ "$@"; }
[ -e "$OUT/.config" ] || mk cpt32_defconfig
source=${ROOTFS_LIST:-$OUT/initramfs/list}
[ "$source" = none ] && source=
"$KERNEL/scripts/config" --file "$OUT/.config" --set-str INITRAMFS_SOURCE "$source"
# the root file system of the disk system; also in a .config made before it
[ -n "$source" ] || "$KERNEL/scripts/config" --file "$OUT/.config" -e EXT4_FS
# for the swap partition of the disk system; also in a .config made before it
"$KERNEL/scripts/config" --file "$OUT/.config" -e SWAP
mk olddefconfig
mk -j"$(nproc)" "${@:-Image}"
