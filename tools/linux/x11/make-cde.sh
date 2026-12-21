#!/bin/bash
# Builds CDE in the work tree of build-cde.sh: make-cde.sh [make args, e.g. -C programs]
set -eu
. "$(dirname "$0")/env.sh"
export PATH="$X11_ROOT/host/bin:$PATH"
cd "$X11_ROOT/build/cde"
# configure's library checks cannot link static X libraries one by one, so XTOOLLIB is given here;
# LINK_CXX makes src32-cc add libc++ to C links (ToolTalk is C++).
# Build-time generators are compiled for the target and cannot run: make them with the host compiler.
if [ ! -s lib/DtTerm/Term/TermLineData.c ]; then
  gcc -w -std=gnu89 -I. -Iinclude -Ilib/DtTerm/Term -Ilib/DtTerm/TermPrim -o "$X11_ROOT/build/lineToData_host" lib/DtTerm/util/lineToData.c
  "$X11_ROOT/build/lineToData_host" -p _DtTerm -f lib/DtTerm/Term/TermLineData.data > lib/DtTerm/Term/TermLineData.c
fi
# Files made from X.src by the CDE traditional cpp (util/tradcpp, a target program here): build it for the host
# and regenerate the ones that came out empty (dtwm.fp, sys.resources, sys.dtwmrc, the *.dt data types ...).
TRADCPP=$X11_ROOT/build/tradcpp_host
[ -x "$TRADCPP" ] || gcc -w -O1 -std=gnu99 -DHAVE_CONFIG_H -Iutil/tradcpp -o "$TRADCPP" util/tradcpp/*.c
find programs lib -name '*.src' | while read -r src; do
  out=${src%.src}
  if [ -e "$out" ] && [ ! -s "$out" ] && [ -s "$src" ]; then
    rm -f "$out"; make -C "$(dirname "$src")" GENCPP="$TRADCPP" "$(basename "$out")" >/dev/null 2>&1 || true
  fi
done
XT="-L$PREFIX/lib -lXm -lXpm -lXmu -lXt -lSM -lICE -lXrender -lXinerama -lXss -lXext -lX11 -lxcb -lXau -lXdmcp"
exec make -k -j6 LINK_CXX=1 XTOOLLIB="-I$PREFIX/include $XT" "$@"
