---
name: linux-swap
description: SRC32 Linux のディスクイメージのスワップパーティション（配置、ヘッダのバイト順、CONFIG_SWAP、検証時の注意）
metadata:
  type: project
---

`make-disk.sh` は ext2（パーティション 1）の後の 1 MiB 境界に `SWAP_MIB`（既定 64、0 でなし）のスワップ（パーティション 2、type 0x82）を足す。ヘッダは `mkdisk.py` が直接書く（ゲストに合わせて big-endian、ページは 4 KiB）。`/etc/rc.sh` が `/dev/idc0p2` があれば `swapon` する。

- `CONFIG_SWAP` は defconfig に無いので `build.sh` が `scripts/config -e SWAP` する（既存の `.config` には defconfig の変更が効かないため）。arch/src32 のスワップ PTE は実装済みだった。
- 検証: BIOS 起動、`--ram 32`、pipeline で、tmpfs に約 49 MiB 書いてスワップに退避させ、`md5sum` がストリームの値と一致した。
- その後の `swapoff` は tmpfs の中身が RAM に入らないため OOM で swapoff 自身が kill される（想定どおり。試すなら先にファイルを消す）。
- `run.py --frames` で打ち切ると testbench は「program did not halt」で終了コード 101 になる。Linux の実行では失敗ではない。
- 未確認: scalar／cached、JIT、GUI からの起動、長時間のスワップ負荷。
- CDE 入り: `SIZE_MIB=128 make-disk.sh ~/busybox-x11/rootfs.list`。`--ram 128` で起動して `cde.sh`、15000 frame でフロントパネルが出る（`--dump-framebuffer` で確認）。
