#!/bin/bash
# Edit a BusyBox .config for SRC32 Linux: static, no PIE, nothing the kernel lacks.
set -eu
cfg=$1
set_y() { sed -i "s/^# $1 is not set/$1=y/; s/^$1=.*/$1=y/" "$cfg"; grep -q "^$1=y" "$cfg" || echo "$1=y" >> "$cfg"; }
set_n() { sed -i "s/^$1=.*/# $1 is not set/" "$cfg"; }
set_y CONFIG_STATIC
set_n CONFIG_PIE
set_n CONFIG_BUILD_LIBBUSYBOX
set_n CONFIG_TC   # needs the CBQ definitions that kernel headers dropped
set_n CONFIG_HWCLOCK   # settimeofday does not exist (64-bit time only)
# Japanese (and other non-Latin) file names and line editing: the defaults show
# everything above U+02FF, and every double width character, as "?".
set_y CONFIG_UNICODE_WIDE_WCHARS
set_y CONFIG_UNICODE_COMBINING_WCHARS
sed -i 's/^CONFIG_LAST_SUPPORTED_WCHAR=.*/CONFIG_LAST_SUPPORTED_WCHAR=0/' "$cfg"
