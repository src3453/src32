#!/bin/sh
# CDE on Xsgc: ToolTalk (ttsession), then dtsession (which starts dtwm). Run it by hand after boot: `cde.sh`.
# CDE wants a host name that resolves and a loopback interface (ToolTalk talks over local RPC).
hostname src32
echo "127.0.0.1 localhost src32" >/etc/hosts
ifconfig lo 127.0.0.1 up 2>/dev/null
mkdir -p /var/run /run /var/tmp /tmp
rpcbind -f >/tmp/rpcbind.log 2>&1 &
sleep 1
# the calendar server of dtcm
if [ -x /bin/rpc.cmsd ]; then
	mkdir -p /var/spool/calendar
	rpc.cmsd >/tmp/cmsd.log 2>&1 &
fi
# dtmail runs setgid "mail"
grep -q '^mail:' /etc/group || echo 'mail:x:12:' >>/etc/group
mkdir -p /var/mail
[ -e /var/mail/root ] || : >/var/mail/root
[ -e /root/.mailrc ] || : >/root/.mailrc
. /bin/startx.sh "$@" || exit 1
export LANG=C XLOCALEDIR=/usr/share/X11/locale
# the front panel's mail control calls strlen(getenv("LOGNAME"))
export LOGNAME=root USER=root SHELL=/bin/sh MAIL=/var/mail/root
export TMPDIR=/tmp
mkdir -p /tmp /var/tmp
# The folder of the panel's Application Manager: an executable file named like an action stands for it.
export DTUSERSESSION=root-src32-0
apps=/var/dt/appconfig/appmanager/$DTUSERSESSION
mkdir -p "$apps"
for a in Dtterm:dtterm TextEditor:dtpad Dtcalc:dtcalc Dtstyle:dtstyle Dtcm:dtcm Dtmail:dtmail Dticon:dticon; do
	[ -x "/bin/${a#*:}" ] && : >"$apps/${a%:*}" && chmod 755 "$apps/${a%:*}"
done
# ToolTalk process types, for the actions that send a message (File Manager, Text Editor ...)
export HOME=${HOME:-/root}
mkdir -p /etc/tt
for t in /usr/dt/appconfig/tttypes/*.ptype; do
	tt_type_comp -s -d system "$t" >>/tmp/tt_type_comp.log 2>&1
done
ttsession -s -d :0 >/tmp/ttsession.log 2>&1 &
sleep 3
# Logging out (the panel's Exit) ends dtsession: stop the session's servers and X, which gives the SGC
# and the VDP back to the text console (the driver restores the console's colors).
(
	dtsession >/tmp/dtsession.log 2>&1
	killall ttsession rpc.cmsd rpcbind 2>/dev/null
	killall Xsgc 2>/dev/null
	sleep 2
	echo "cde.sh: logged out; run cde.sh to start the desktop again" >/dev/tty0
) &
echo "cde.sh: started"
