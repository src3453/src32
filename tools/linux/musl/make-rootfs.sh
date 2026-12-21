#!/bin/bash
# Write the gen_init_cpio list of a BusyBox root file system, for ROOTFS_LIST
# of tools/linux/build.sh. Run on Linux.
#
#   BB_OUT     OUT of build-busybox.sh                 (default ~/busybox-src32-build)
#   SELFTEST   a shell script to run at boot, then power off (optional)
#   LIST       the list to write                       (default $BB_OUT/rootfs.list)
#   EXTRA      a file of more gen_init_cpio lines (programs, files) to append (optional)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
BB_OUT=${BB_OUT:-$HOME/busybox-src32-build}
LIST=${LIST:-$BB_OUT/rootfs.list}
{
  for d in /bin /sbin /usr /usr/bin /usr/sbin /usr/share /usr/share/udhcpc /etc /dev /proc /sys /tmp /root; do
    echo "dir $d 755 0 0"
  done
  echo "nod /dev/console 600 0 0 c 5 1"
  echo "file /bin/busybox $BB_OUT/busybox 755 0 0"
  # every applet is a symbolic link to busybox
  while read -r path; do
    [ "$path" = /bin/busybox ] && continue
    echo "slink $path /bin/busybox 777 0 0"
  done < "$BB_OUT/busybox.links"
  echo "slink /init /bin/busybox 777 0 0"
  echo "file /etc/inittab $here/rootfs/etc/inittab 644 0 0"
  echo "file /etc/rc.sh $here/rootfs/etc/rc.sh 755 0 0"
  echo "file /etc/profile $here/rootfs/etc/profile 644 0 0"
  echo "file /usr/share/udhcpc/default.script $here/rootfs/etc/udhcpc.script 755 0 0"
  echo "file /etc/passwd $here/rootfs/etc/passwd 644 0 0"
  echo "file /etc/group $here/rootfs/etc/group 644 0 0"
  if [ -n "${SELFTEST:-}" ]; then
    echo "file /etc/selftest $SELFTEST 755 0 0"
  fi
  if [ -n "${EXTRA:-}" ]; then cat "$EXTRA"; fi
} > "$LIST"
echo "$LIST"
