#!/bin/bash
# The disk system: a kernel with no initramfs and an ext2 root partition that is
# read on demand, with a swap partition, on one bootable IDC disk image. Run on Linux/WSL.
#
#   make-disk.sh [ROOTFS_LIST]   a gen_init_cpio list, as written by
#                                musl/make-rootfs.sh, make-demo-rootfs.sh or
#                                x11/make-x11-rootfs.sh
#                                (default ~/busybox-demo/rootfs.list)
#   DISK      the image to write                  (default ~/linux-disk/linux.img)
#   OUT       kernel build directory              (default $KERNEL-disk-build)
#   SIZE_MIB  root file system size               (default: the files plus free space)
#   SWAP_MIB  swap partition size, 0 for none     (default 64)
# LLVM_BIN and KERNEL are those of build.sh. The kernel's device tree must have
# root=/dev/idc0p1 in bootargs.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
list=${1:-$HOME/busybox-demo/rootfs.list}
export KERNEL=${KERNEL:-$HOME/linux-src32}
export OUT=${OUT:-$KERNEL-disk-build}
DISK=${DISK:-$HOME/linux-disk/linux.img}
[ -f "$list" ] || { echo "no root file system list: $list" >&2; exit 1; }
mkdir -p "$(dirname "$DISK")"

ROOTFS_LIST=none "$here/build.sh" >/dev/null
grep -q 'root=/dev/idc0p1' "$KERNEL/arch/src32/boot/dts/cpt32.dts" ||
	{ echo "cpt32.dts has no root=/dev/idc0p1" >&2; exit 1; }
python3 "$here/boot/mkroot.py" "$list" -o "$OUT/root.ext2" ${SIZE_MIB:+--size-mib "$SIZE_MIB"}
python3 "$here/boot/mkdisk.py" "$OUT/arch/src32/boot/Image" --root "$OUT/root.ext2" --swap-mib "${SWAP_MIB:-64}" -o "$DISK"
