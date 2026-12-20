---
name: linux-idc-disk
description: SRC32 Linux の IDC ディスクドライバ（PIO の blk-mq）の設計と落とし穴
metadata:
  type: project
---

`drivers/block/cpt32_idc.c`（`cpt32,pec-idc`、reg 0x80041000 の 0x1000、`BLK_DEV_CPT32_IDC`）。起動時に slot 0..3 を IDENTIFY し、接続済みの slot を `idc<slot>` として登録する。`CONFIG_BLOCK` と `EXT2_FS` を defconfig で有効にした。

- **PIO**: READ/WRITE は 1 コマンドで要求全体（`blk_rq_sectors`）を出し、sector ごとに DRQ を待って DATA（8-bit）を 512 回読み書きする。最後に DONE を待って W1C でクリアする。エミュレータは媒体の latency と rate で sector を進める（HDD 既定は 10 ms＋5 MB/s）ので、待ちは `usleep_range` で、`BLK_MQ_F_BLOCKING`（queue_rq が眠れる）にしている。コントローラは全 slot で 1 コマンドずつなので mutex を 1 つ持つ。
- **割り込みは使わない**: 完了 IRQ（IRQ 2）は最後の byte を移し終えてから立つので、sector ごとの DRQ 待ちの役に立たない。DTS には interrupts を書いてあるが、ドライバは読まない。DMA（BMC/DMAC）はまだ。
- **`disk->minors` を設定しない**: major を指定しないとき `add_disk` は minors が 0 でないと -EINVAL を返す（最初に 16 を入れて失敗した）。拡張 minor（major 259）になり、パーティションも使える。
- **`mkdir /mnt` が rootfs に無い**。ext2 を試すときは自分で作る。
- 検証: `python tools/linux/run.py IMAGE --disk IMG --disk-out OUT --input ...`（`--disk` はコピーを使うので元は壊れない。`--disk-out` で slot 0 の結果を取り出す）。WSL の `mke2fs -t ext2 -b 1024 -O ^resize_inode -d DIR img 4M` で作った ext2 をマウントし、300 KB の SHA-1 一致、書き込み後 `e2fsck` が clean だった。raw の dd 読み書き（read-modify-write 含む）も確認済み。
- **未確認**: read-only 媒体（`set_disk_ro` だけ）、FDD、複数 slot、HDD 以外の速度、JIT・他の CPU、大きな転送の速度（PIO は 1 byte ごとの MMIO で遅い）。

関連: [[linux-pec-rng-rtc-mouse-pad]]、DMA は [[spec_BMC_DMAC]] を実装するときに載せ替える。