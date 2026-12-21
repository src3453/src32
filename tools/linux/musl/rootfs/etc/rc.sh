#!/bin/sh
# The system's start-up script. With /etc/selftest present the machine runs it
# (see test_busybox.py) and powers off when it is done.
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mkdir -p /tmp /root
# make-disk.sh puts the swap area in partition 2 of the boot disk.
[ -b /dev/idc0p2 ] && swapon /dev/idc0p2
if [ -x /etc/selftest ]; then
	/etc/selftest
	echo "BBTEST DONE"
	poweroff -f
fi
