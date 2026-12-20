---
name: linux-vdp-fb
description: SRC32 Linux の VDP ビットマップ fbdev（RGB555）の設計と PCG コンソールとの関係
metadata:
  type: project
---

`drivers/video/fbdev/cpt32fb.c`（`cpt32,vdp-fb`、reg 0x10100000 の 0x25800、`FB_CPT32`）。320x240、RGB555（VDP の BITMAP_COLOR_MODE 1、VRAM 0x100000、big-endian 16-bit、bit 15 予約）。`/dev/fb0` は devtmpfs で出る。`FB_DEFAULT_IOMEM_OPS` で read/write/mmap と cfb の描画関数が付く。

- **PCG コンソールとは排他**: PCG の文字セルは背景も不透明（背景透明は仕様に無い）なので、ビットマップはグラフィックスモード（DISPLAY_MODE 0、PCG_OVERLAY 0）でしか見えない。そこで fb は **open で** グラフィックスモードに切り替え、最後の **release で** 元の値（enable／mode／format／overlay）に戻す。シェルの `exec 3>/dev/fb0` のように fd を開いたままにしないと、`dd` の終了で画面がコンソールに戻る。Foundation の `fb_open`/`fb_close` と同じ方式。fbcon は使わない（`FRAMEBUFFER_CONSOLE` は無効）。
- **領域**: VDP のレジスタ（0x80000000）と VRAM 先頭は PCG コンソールの `display@80000000` が `devm_platform_ioremap_resource` で要求している。fb は VRAM の RGB555 領域だけを自分の reg に持ち、レジスタは `devm_ioremap` で領域を要求せずに触る。
- 色: R が bit 14..10、G が 9..5、B が 4..0。`fb_bitfield` は `offset 10/5/0, length 5`（big-endian の 16-bit ワードをそのまま書く）。
- 検証: 色の帯を作った 153600 byte（300 sector）の raw イメージを `--disk` で IDC に渡し、`exec 3>/dev/fb0; dd if=/dev/idc0 bs=512 count=300 >&3` で書く。testbench の `--dump-framebuffer X.ppm`（`run.py` では `--` の後ろ）で画素を確認した（白・赤・緑・青が一致）。fd を閉じると 640x240 のコンソールに戻る。
- **未確認**: `mmap`（ユーザー空間のポインタ書き込み）、320x240 以外のモード（640x480 の INDEX8、RGB888）、CLUT／256 色、VSync の待ち、GUI での目視、描画の遅さ（VRAM は 1 アクセスずつ待つ。書き込みはワード単位が有利）。

関連: [[linux-pcg-keyboard-console]]、ディスクから書く手順は [[linux-idc-disk]]。