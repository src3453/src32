#!/usr/bin/env bash
# rvemu 用の Buildroot Linux を作る（Linux／WSL で実行）。
#
#   build.sh BUILDROOT_DIR OUTPUT_DIR [DEST_DIR]
#
# BUILDROOT_DIR は展開済みの Buildroot。OUTPUT_DIR は Linux のファイルシステム上に置く
# （WSL の /mnt/c は不可）。DEST_DIR を指定すると fw_payload.bin と rvemu.dtb をコピーする。
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
buildroot=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
dest=${3:-}

# Windows の PATH（空白を含む）を持ち込むと Buildroot が止まる。
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

# 設定は out に写してから使う（改行コードを LF にそろえる）。
mkdir -p "$out/rvemu"
for f in rvemu_defconfig kernel.fragment rvemu.dts post-build.sh; do
    tr -d '\r' < "$here/$f" > "$out/rvemu/$f"
done
chmod +x "$out/rvemu/post-build.sh"
br() { make -C "$buildroot" O="$out" RVEMU_DIR="$out/rvemu" "$@"; }

br BR2_DEFCONFIG="$out/rvemu/rvemu_defconfig" defconfig

# kernel の設定は allnoconfig に fragment を重ねて作る。
if [ ! -s "$out/rvemu/kernel.config" ]; then
    : > "$out/rvemu/kernel.config"
    br toolchain host-flex host-bison
    br linux-extract
    linux=$(echo "$out"/build/linux-[0-9]*)
    tmp=$out/rvemu/kconfig
    PATH="$out/host/bin:$PATH" make -C "$linux" O="$tmp" ARCH=riscv CROSS_COMPILE="$out/host/bin/riscv32-buildroot-linux-musl-" \
        KCONFIG_ALLCONFIG="$out/rvemu/kernel.fragment" allnoconfig
    cp "$tmp/.config" "$out/rvemu/kernel.config"
fi

br
# OpenSBI の payload は kernel（initramfs 入り）が変わっても作り直されないので、毎回作る。
br opensbi-rebuild all

"$out"/build/linux-[0-9]*/scripts/dtc/dtc -I dts -O dtb -o "$out/images/rvemu.dtb" "$out/rvemu/rvemu.dts"
if [ -n "$dest" ]; then
    mkdir -p "$dest"
    cp "$out/images/fw_payload.bin" "$out/images/rvemu.dtb" "$dest/"
fi
ls -l "$out/images"
