#!/bin/bash
# Builds the X test clients (clients/*.c) against the libX11 of build-deps.sh into $OUT.
#   OUT   (default $X11_ROOT/clients)
set -eu
. "$(dirname "$0")/env.sh"
OUT=${OUT:-$X11_ROOT/clients}
mkdir -p "$OUT"
for src in "$here_x11"/clients/*.c; do
  n=$(basename "${src%.c}")
  libs="-lX11 -lxcb -lXau"
  # Xt/Motif clients (need build-motif.sh)
  case $n in motif*) libs="-lXm -lXpm -lXmu -lXt -lSM -lICE -lXext $libs" ;; esac
  "$SRC32_CC" -O1 -w -I"$PREFIX/include" -c "$src" -o "$OUT/$n.o"
  "$SRC32_CC" "$OUT/$n.o" -L"$PREFIX/lib" $libs -o "$OUT/$n"
  ls -l "$OUT/$n"
done
