#!/bin/bash
# The X11 system: BusyBox plus Xsgc, xkbcomp, fonts, XKB data and the X clients, and the kernel
# Image with it as the initramfs. Run on Linux/WSL after build-musl.sh, build-busybox.sh,
# build-deps.sh and build-xserver.sh.
#
#   OUT       where the list goes                 (default ~/busybox-x11)
#   SELFTEST  a script to run at boot (default none; rootfs/x11test.sh is the X self test)
#   FULL=1    also add vputest, sgctest and gldemo (they cannot run while X holds /dev/sgc)
# Prints the Image path; start it with `python tools/linux/run.py IMAGE -i`.
set -eu
. "$(dirname "$0")/env.sh"
linux=$(cd "$here_x11/.." && pwd)
OUT=${OUT:-$HOME/busybox-x11}
KOUT=${KOUT:-$HOME/linux-src32-build}
STRIP=$LLVM_BIN/llvm-strip
mkdir -p "$OUT"

"$here_x11/build-clients.sh" >/dev/null
"$SRC32_CC" -c -O1 -w "$linux/init/pcgmode.c" -o "$OUT/pcgmode.o"
"$SRC32_CC" "$OUT/pcgmode.o" -o "$OUT/pcgmode"
# The CDE programs the front panel and its actions start (built by make-cde.sh). dtexec runs every
# COMMAND action: without it nothing on the panel starts, not even a terminal. CDE_APPS=0 leaves the
# large applications out (a smaller initramfs).
cde=$X11_ROOT/build/cde
if [ -d "$cde/programs" ]; then
  progs="dtsession/dtsession dtwm/dtwm dtterm/dtterm dtexec/dtexec"
  [ "${CDE_APPS:-1}" = 0 ] || progs="$progs dtaction/dtaction dtfile/dtfile dtpad/dtpad dtstyle/dtstyle
    dtcalc/dtcalc dtcm/dtcm/dtcm dtmail/dtmail/dtmail dticon/dticon
    dtcm/server/rpc.cmsd"
  for p in $progs; do
    [ -x "$cde/programs/$p" ] || { echo "not built: programs/$p (run make-cde.sh)" >&2; exit 1; }
    cp "$cde/programs/$p" "$X11_ROOT/clients/"
  done
  cp "$cde/lib/tt/bin/tt_type_comp/tt_type_comp" "$X11_ROOT/clients/"
fi
python3 "$here_x11/mkdata.py" "$X11_ROOT/debs/x" "$OUT/data" "$OUT/data.list" >/dev/null
"$STRIP" -o "$OUT/Xsgc" "$X11_ROOT/build/xserver/hw/kdrive/sgc/Xsgc"
"$STRIP" -o "$OUT/xkbcomp" "$PREFIX/bin/xkbcomp"
for c in "$X11_ROOT"/clients/*; do case $c in *.o) ;; *) "$STRIP" -o "$OUT/$(basename "$c")" "$c" ;; esac; done

{
  cat "$OUT/data.list"
  echo "file /bin/Xsgc $OUT/Xsgc 755 0 0"
  echo "file /bin/xkbcomp $OUT/xkbcomp 755 0 0"
  for c in "$X11_ROOT"/clients/*; do
    case $c in
      *.o) ;;
      */dtmail) echo "file /bin/dtmail $OUT/dtmail 2755 0 12" ;;  # setgid "mail" (cde.sh), which dtmail insists on
      *) echo "file /bin/$(basename "$c") $OUT/$(basename "$c") 755 0 0" ;;
    esac
  done
  # the console tools and the double width font (pcgmode 2 shows Japanese; as make-demo-rootfs.sh)
  echo "file /bin/pcgmode $OUT/pcgmode 755 0 0"
  echo "dir /lib 755 0 0"; echo "dir /lib/firmware 755 0 0"; echo "dir /lib/firmware/cpt32 755 0 0"
  echo "file /lib/firmware/cpt32/unifont-bmp.chr $linux/../../assets/unifont-bmp.chr 644 0 0"
  echo "file /bin/startx.sh $here_x11/rootfs/startx.sh 755 0 0"
  echo "file /bin/x11test.sh $here_x11/rootfs/x11test.sh 755 0 0"
  echo "file /bin/cde.sh $here_x11/rootfs/cde.sh 755 0 0"
  "$here_x11/stage-dt.sh"
  echo "file /etc/motd $here_x11/rootfs/motd 644 0 0"
  echo "file /etc/netconfig $here_x11/rootfs/netconfig 644 0 0"
  echo "file /etc/services $here_x11/rootfs/services 644 0 0"
  echo "file /etc/rpc $here_x11/rootfs/rpc 644 0 0"
  echo "slink /etc/mtab /proc/mounts 777 0 0"
} > "$OUT/extra.list"
EXTRA=$OUT/extra.list LIST=$OUT/rootfs.list SELFTEST=${SELFTEST:-} "$linux/musl/make-rootfs.sh" >/dev/null
ROOTFS_LIST=$OUT/rootfs.list "$linux/build.sh" >/dev/null
ls -l "$KOUT/arch/src32/boot/Image"
