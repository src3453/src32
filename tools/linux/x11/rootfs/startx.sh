#!/bin/sh
# Starts Xsgc on display :0 (the SGC screen) and waits until it answers.
#   startx.sh [Xsgc options]
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=${HOME:-/root}
mkdir -p /tmp/.X11-unix
rm -f /tmp/.X11-unix/X0 /tmp/.X0-lock
Xsgc :0 -nolisten tcp -noreset -br -fp /usr/share/fonts/X11/misc "$@" >/tmp/Xsgc.log 2>&1 &
xpid=$!
n=0
while [ ! -S /tmp/.X11-unix/X0 ] && kill -0 $xpid 2>/dev/null && [ $n -lt 600 ]; do
	sleep 1
	n=$((n + 1))
done
[ -S /tmp/.X11-unix/X0 ] || { echo "Xsgc did not start (after $n s):"; cat /tmp/Xsgc.log; exit 1; }
echo "Xsgc is up after $n s"
export DISPLAY=:0
