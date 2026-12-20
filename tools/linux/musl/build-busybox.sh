#!/bin/bash
# Build a static BusyBox for SRC32 Linux against the musl of build-musl.sh and
# write a gen_init_cpio list for tools/linux/build.sh (ROOTFS_LIST). Run on Linux.
#
#   BUSYBOX_SRC  an extracted busybox-1.36.1 tree                 (required)
#   SYSROOT      $OUT/sysroot of build-musl.sh        (default ~/musl-src32-build/sysroot)
#   OUT          build directory                      (default ~/busybox-src32-build)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
BUSYBOX_SRC=${BUSYBOX_SRC:?set BUSYBOX_SRC to an extracted busybox-1.36.1}
export SYSROOT=${SYSROOT:-$HOME/musl-src32-build/sysroot}
OUT=${OUT:-$HOME/busybox-src32-build}

rm -rf "$OUT/src"; mkdir -p "$OUT"
cp -a "$BUSYBOX_SRC" "$OUT/src"
cd "$OUT/src"
mk() { make -k CC="$here/src32-cc" HOSTCC=gcc AR="${LLVM_BIN:-$HOME/llvm-src32-build/bin}/llvm-ar" \
  SKIP_STRIP=y "$@"; }
mk defconfig >/dev/null
"$here/busybox.config.sh" .config
mk oldconfig </dev/null >/dev/null
mk -j"$(nproc)" busybox >"$OUT/make.log" 2>&1 || { tail -40 "$OUT/make.log"; exit 1; }
mk busybox.links >/dev/null
cp busybox "$OUT/busybox"
cp busybox.links "$OUT/busybox.links"
ls -l "$OUT/busybox"
