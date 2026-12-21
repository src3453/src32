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
# No File Manager and Help windows at login: they cover the whole 640x480 screen and the front panel,
# cost memory, and there are no help volumes. The panel starts the File Manager when asked.
sed -i '/^dtsmcmd /d' "$dt/config/C/sys.session"
cp "$src"/dtwm/sys.dtwmrc "$dt/config/C/"
cp "$src"/dtsession/Dtsession "$dt/app-defaults/C/"
mkdir -p "$dt/appconfig/types/C" "$dt/appconfig/icons/C"
cp "$src"/types/*.dt "$src"/types/dtwm.fp "$dt/appconfig/types/C/"
# icons: the front panel's own (Fp*) and the ones dtwm.fp names (DthonFP Dthover Dtinfo DtMail DtMnew Dtpaint)
for g in 'Fp*' 'DthonFP*' 'Dthover*' 'Dtinfo*' 'DtMail*' 'DtMnew*' 'Dtpaint*'; do cp "$src"/icons/$g "$dt/appconfig/icons/C/" 2>/dev/null || true; done
# ToolTalk process types (which program to start for a message, e.g. "dtfile -noview"); cde.sh
# compiles them with tt_type_comp. The host cpp strips the comments.
mkdir -p "$dt/appconfig/tttypes"
for t in dtfile dtpad dtcm dtmail dticon dtterm; do
  gcc -E -P -x c "$src/tttypes/$t.ptype" -o "$dt/appconfig/tttypes/$t.ptype"
done
# file, folder and application icons of the File Manager and the actions
[ "${CDE_APPS:-1}" = 0 ] || cp "$src"/icons/Dt* "$dt/appconfig/icons/C/"
# the applications' resources (without them their layout and labels are broken)
for a in dtstyle/Dtstyle dtfile/Dtfile dtpad/Dtpad dtcalc/Dtcalc dtterm/Dtterm dtmail/dtmail/Dtmail \
  dtcm/dtcm/Dtcm dticon/Dticon dtaction/Dtaction; do
  [ -s "$src/$a" ] && cp "$src/$a" "$dt/app-defaults/C/"
done
cp "$src"/dtwm/Dtwm.defs "$dt/app-defaults/C/Dtwm" 2>/dev/null || true
# The %|nls-N-#default#|% markers are for message catalogs (not built): keep the defaults.
find "$dt" -type f \( -name '*.dt' -o -name '*.fp' -o -name 'sys.*' -o -path '*/app-defaults/*' \) \
  -exec sed -i 's/%|nls-[0-9]*-#\([^#]*\)#|%\?/\1/g' {} +
(cd "$dt" && find . -type d | sort | while read -r d; do echo "dir /usr/dt/${d#./} 755 0 0" | sed 's|/\.||'; done
 echo "dir /usr/dt/bin 755 0 0"
 for c in dtwm dtterm dtsession dtstyle dtfile dtpad dtcalc dtaction dtexec dtcm dtmail dticon; do [ -e "$X11_ROOT/clients/$c" ] && echo "slink /usr/dt/bin/$c /bin/$c 777 0 0"; done
 echo "dir /usr/share 755 0 0"; echo "dir /usr/share/X11 755 0 0"; echo "dir /usr/share/X11/locale 755 0 0"
 for l in C en_US.UTF-8; do echo "dir /usr/share/X11/locale/$l 755 0 0"; for f in "$PREFIX/share/X11/locale/$l"/*; do echo "file /usr/share/X11/locale/$l/$(basename "$f") $f 644 0 0"; done; done
 for f in locale.dir locale.alias compose.dir; do echo "file /usr/share/X11/locale/$f $PREFIX/share/X11/locale/$f 644 0 0"; done
 find . -type f | sort | while read -r f; do echo "file /usr/dt/${f#./} $dt/${f#./} 644 0 0"; done)
