#!/bin/bash
# The interactive BusyBox system: BusyBox (ash is /bin/sh) as init, the demo and
# test programs of the CPT32 drivers (vputest, sgctest, gldemo), the console's
# double width font, and the kernel
# Image with it all as the initramfs. Run on Linux/WSL after build-musl.sh and
# build-busybox.sh; headers_install must have run for the kernel in $KOUT.
#
#   OUT   where the programs and list go     (default ~/busybox-demo)
# Prints the Image path; start it with `python tools/linux/run.py IMAGE -i`.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
linux=$(cd "$here/.." && pwd)
OUT=${OUT:-$HOME/busybox-demo}
KOUT=${KOUT:-$HOME/linux-src32-build}
CC=$here/src32-cc
mkdir -p "$OUT"

OUT=$OUT/gl "$linux/gl/build.sh" >/dev/null
OUT=$OUT/sgc "$linux/sgc/build.sh" >/dev/null
"$CC" -c -O1 -w -I "$KOUT/usr/include" "$linux/init/vputest.c" -o "$OUT/vputest.o"
"$CC" "$OUT/vputest.o" -o "$OUT/vputest"
"$CC" -c -O1 -w "$linux/init/pcgmode.c" -o "$OUT/pcgmode.o"
"$CC" "$OUT/pcgmode.o" -o "$OUT/pcgmode"

cat > "$OUT/extra.list" <<LIST
file /bin/vputest $OUT/vputest 755 0 0
file /bin/pcgmode $OUT/pcgmode 755 0 0
file /bin/sgctest $OUT/sgc/sgctest 755 0 0
file /bin/gldemo $OUT/gl/gldemo 755 0 0
file /etc/motd $here/rootfs/etc/motd 644 0 0
dir /lib 755 0 0
dir /lib/firmware 755 0 0
dir /lib/firmware/cpt32 755 0 0
file /lib/firmware/cpt32/unifont-bmp.chr $linux/../../assets/unifont-bmp.chr 644 0 0
LIST
EXTRA=$OUT/extra.list LIST=$OUT/rootfs.list "$here/make-rootfs.sh" >/dev/null
ROOTFS_LIST=$OUT/rootfs.list "$linux/build.sh" >/dev/null
ls -l "$KOUT/arch/src32/boot/Image"
