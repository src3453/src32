#!/bin/sh
# CDE on Xsgc: ToolTalk (ttsession), then dtsession (which starts dtwm). Run it by hand after boot: `cde.sh`.
# CDE wants a host name that resolves and a loopback interface (ToolTalk talks over local RPC).
hostname src32
echo "127.0.0.1 localhost src32" >/etc/hosts
ifconfig lo 127.0.0.1 up 2>/dev/null
mkdir -p /var/run /run /var/tmp /tmp
rpcbind -f >/tmp/rpcbind.log 2>&1 &
sleep 1
. /bin/startx.sh "$@" || exit 1
export LANG=C XLOCALEDIR=/usr/share/X11/locale
# the front panel's mail control calls strlen(getenv("LOGNAME"))
export LOGNAME=root USER=root SHELL=/bin/sh MAIL=/var/mail/root
export TMPDIR=/tmp
mkdir -p /tmp /var/tmp
ttsession -s -d :0 >/tmp/ttsession.log 2>&1 &
sleep 3
dtsession >/tmp/dtsession.log 2>&1 &
echo "cde.sh: started"
