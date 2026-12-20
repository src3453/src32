#!/bin/sh
# Self test of the X system: start Xsgc, run xtest. Used as /etc/selftest or by hand.
. /bin/startx.sh "$@" || exit 1
xtest 5
echo "x11test: xtest exit $?"
