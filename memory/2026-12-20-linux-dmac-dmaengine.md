---
name: linux-dmac-dmaengine
description: SRC32 Linux の DMAC（dmaengine）ドライバと IDC の DMA 化、速度の測定結果
metadata:
  type: project
---

`drivers/dma/cpt32-dmac.c`（`cpt32,dmac`、reg 0x80050000、IRQ 1、`CPT32_DMAC`）。6 チャネル、`virt-dma` で descriptor を管理し、1 descriptor が 1 回の転送。dmaengine には **memcpy** と、IDC DATA 向けの **単一エントリの slave（`prep_slave_sg` で `sg_len == 1` のみ）** を出す。BitBlt（2D、ROP、カラーキー）は使わない。DT の `#dma-cells = <1>` はチャネル番号（IDC は ch0。`dmas = <&dmac 0>; dma-names = "data"`）。BMC（0x80060000）の優先度は触らない（既定のまま）。

- **幅**: memcpy は src|dst|len の整列で 32/16/8 bit を選ぶ。slave は 8 bit 固定、IDC の DATA（0x80041024）は固定アドレス側。
- **IDC は 1 コマンド＝1 回の DMAC 転送（count は SECTOR_COUNT×512 と完全一致）**。ばらけたページの scatter-gather は使えないので、IDC ドライバは 128 KiB の連続の bounce buffer に `memcpy_from_bvec`／`memcpy_to_bvec` で出し入れする。順序は **IDC のコマンドを先に出し、DMAC を後で始める**（DMAC は IDC が待っていない転送を拒否する）。bounce が取れない、または `dmas` が無いときは従来の PIO に戻る（`dev_info` が "DMA" か "programmed I/O" を出す）。
- **dmaengine の `device_prep_slave_sg` は `sg_dma_address`／`sg_dma_len` を読む**（`dma_map_single` した 1 エントリ）。`dmaengine_prep_slave_single` は 1 エントリの sg に変換して呼ぶ。
- DMA アドレスは物理アドレスそのもの（RAM は物理 0、カーネルは 0xC0000000）。ドライバ側の変換は無い。
- **検証**: `dmatest`（`CONFIG_DMATEST`）で `echo dma0chan2 > /sys/module/dmatest/parameters/channel; echo 1 > .../run`。非整列サイズ（4099）を含め 20 回 0 failures。IDC は ext2 の読み（300 KB の SHA-1 一致）・書き・`e2fsck` clean を DMA 経路で確認。
- **速度（testbench の仮想時間、HDD 既定 5 MB/s・10 ms）**: `dd bs=64k count=16` が PIO で 2.6 MB/s、DMA で 1.7 MB/s で、**DMA のほうが遅い**。PIO はメディアの速度（コマンドごとに 10 ms のレイテンシ）で既に頭打ち。DMA 版は 1 コマンドあたり約 12 ms 余計にかかっていて、HALT 中の時間スキップがタイマーの期限までしか進まず、DMA 完了の割り込みの処理が次の tick（10 ms）まで遅れる可能性がある（**未検証の仮説**）。実機（FPGA）の効果とは別。CPU の負荷は測っていない。
- **未確認**: `FND_MM` 以外の CPU（scalar／cached）と L1 キャッシュのコヒーレンシ（DMA の後に CPU が古い値を読まないか。pipeline の既定で OK だっただけ）、複数チャネルの同時使用、BMC の優先度設定、DMAC を使う他のデバイス（SGU の FIFO への DMA、VRAM への BitBlt）。

関連: [[linux-idc-disk]]、[[linux-sgu-alsa]]（FIFO は DMAC の固定宛先転送で書ける）。