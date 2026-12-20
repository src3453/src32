#!/bin/bash
# The /usr/dt files dtsession and dtwm read (palettes, resources, session, window menus), copied from the
# CDE build tree to $X11_ROOT/dt, and a gen_init_cpio list of them on stdout.
set -eu
. "$(dirname "$0")/env.sh"
src=$X11_ROOT/build/cde/programs
dt=$X11_ROOT/dt
rm -rf "$dt"
mkdir -p "$dt/palettes" "$dt/config/C" "$dt/app-defaults/C"
cp "$src"/palettes/*.dp "$dt/palettes/"
cp "$src"/dtsession/sys.resources "$src"/dtsession/sys.font "$src"/dtsession/sys.session "$dt/config/C/"
cp "$src"/dtwm/sys.dtwmrc "$dt/config/C/"
cp "$src"/dtsession/Dtsession "$dt/app-defaults/C/"
cp "$src"/dtwm/Dtwm.defs "$dt/app-defaults/C/Dtwm" 2>/dev/null || true
(cd "$dt" && find . -type d | sort | while read -r d; do echo "dir /usr/dt/${d#./} 755 0 0" | sed 's|/\.||'; done
 echo "dir /usr/dt/bin 755 0 0"
 for c in dtwm dtterm dtsession dtstyle dtfile dtpad dtcalc dtaction; do [ -e "$X11_ROOT/clients/$c" ] && echo "slink /usr/dt/bin/$c /bin/$c 777 0 0"; done
 find . -type f | sort | while read -r f; do echo "file /usr/dt/${f#./} $dt/${f#./} 644 0 0"; done)
