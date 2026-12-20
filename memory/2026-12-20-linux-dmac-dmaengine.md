---
name: linux-dmac-dmaengine
description: SRC32 Linux の DMAC（dmaengine）ドライバと IDC の DMA 化、速度の測定結果
metadata:
  type: project
---

`drivers/dma/cpt32-dmac.c`（`cpt32,dmac`、reg 0x80050000、IRQ 1、`CPT32_DMAC`）。6 チャネル、`virt-dma` で descriptor を管理し、1 descriptor が 1 回の転送。dmaengine には **memcpy** と、IDC DATA 向けの **単一エントリの slave（`prep_slave_sg` で `sg_len == 1` のみ）** を出す。BitBlt（2D、ROP、カラーキー）は使わない。DT の `#dma-cells = <1>` はチャネル番号（IDC は ch0。`dmas = <&dmac 0>; dma-names = "data"`）。BMC（0x80060000）の優先度は触らない（既定のまま）。

- **幅**: memcpy は src|dst|len の整列で 32/16/8 bit を選ぶ。slave は 8 bit 固定、IDC の DATA（0x80041024）は固定アドレス側。
- **IDC は 1 コマンド＝1 回の DMAC 転送（count は SECTOR_COUNT×512 と完全一致）**。ばらけたページの scatter-gather は使えないので、IDC ドライバは `blk_rq_nr_phys_segments(rq) == 1`（物理的に連続した 1 区間）の要求だけを `blk_rq_map_sg` → `dma_map_sg` で直接 DMA にし、それ以外と `dmas` の無い構成は PIO にする。順序は **IDC のコマンドを先に出し、DMAC を後で始める**（DMAC は IDC が待っていない転送を拒否する）。起動ログの `dev_info` に方式が出る。`/proc/interrupts` の `cpt32-dmac` の回数で DMA の使用を数えられる（ext2 のマウントと 1 ブロックの読みが主）。`/sys/class/dma/*/memcpy_count` はスレーブ転送では増えない。
- **dmaengine の `device_prep_slave_sg` は `sg_dma_address`／`sg_dma_len` を読む**（`dma_map_single` した 1 エントリ）。`dmaengine_prep_slave_single` は 1 エントリの sg に変換して呼ぶ。
- DMA アドレスは物理アドレスそのもの（RAM は物理 0、カーネルは 0xC0000000）。ドライバ側の変換は無い。
- **検証**: `dmatest`（`CONFIG_DMATEST`）で `echo dma0chan2 > /sys/module/dmatest/parameters/channel; echo 1 > .../run`。非整列サイズ（4099）を含め 20 回 0 failures。IDC は ext2 の読み（300 KB の SHA-1 一致）・書き・`e2fsck` clean を DMA 経路で確認。
- **速度の調査（結論）**: 最初の実装は 128 KiB の連続 bounce buffer を介していて、`dd bs=64k` が PIO 2.6 MB/s に対して DMA 1.7 MB/s と遅かった。ゲスト内で `ktime` を取ると、DMA 転送そのものは 128 KiB で 36.5 ms で、`10 ms + 131072/(5 MB/s)` のメディアの速度どおりだった。遅い原因は **bounce buffer から bio へ戻す CPU コピー（128 KiB で 22 ms ≒ 6 MB/s。16 byte ごとのループが約 130 cycle で、このエミュレータの CPU はメモリアクセスが遅い）**。PIO は同じ CPU 仕事をメディア待ちの時間に重ねられるので隠れる。エミュレータの HALT 時間スキップが原因という最初の仮説は誤りで、コマンド間の隙間は 2〜20 ms で小さかった。そこで bounce をやめ、コピー不要な場合だけ DMA にした（`dd` は PIO と同じ 2.2〜2.6 MB/s に戻り、ext2 と fsck も通る）。`bs=4k..128k` で転送サイズへの依存はほとんど無い。
- **未確認**: `FND_MM` 以外の CPU（scalar／cached）と L1 キャッシュのコヒーレンシ（DMA の後に CPU が古い値を読まないか。pipeline の既定で OK だっただけ）、複数チャネルの同時使用、BMC の優先度設定、DMAC を使う他のデバイス（SGU の FIFO への DMA、VRAM への BitBlt）。

関連: [[linux-idc-disk]]、[[linux-sgu-alsa]]（FIFO は DMAC の固定宛先転送で書ける）。