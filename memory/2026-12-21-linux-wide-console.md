---
name: linux-wide-console
description: CPT32 Linux の PCG コンソールの全角表示（SCREEN_MODE 3 の WIDE_KIND）と日本語入出力の落とし穴
metadata:
  type: project
---

`pcgmode 2`（80x30、8x16）で全角 BMP 文字を 2 セルの 16x16 で表示する（`~/linux-src32` の `cpt32con.c`、`vt.c`、`console.h`）。「16x16 の 2 バイト表示」は VDP の SCREEN_MODE 2（20x15）ではなく、この 80x30 半角セルの方を指す。

- 字形は ROM ではなく VRAM 0x200000（Foundation と同じ位置、2 MiB）。`request_firmware("cpt32/unifont-bmp.chr")` を mode 2 に切り替えるたびに読み直す。`request_firmware` は眠るので console_lock の外で呼ぶ。この VRAM は devm で予約せず一時 `ioremap` する（fb の領域 0x10100000 と重ねて予約すると失敗する）。
- 文字コードは画面バッファに残らない。`vc_uni_lines`（全角を書くと VT が確保する）から取り、2 セル目は U+200B。片側を上書きすると VT はもう片側を描き直さないので、ドライバは左右 1 セルも描き直す。
- VT は CP437 にない字を反転色の `?` にし、行末では全角の 2 セルを別の行に分ける。`consw.con_draws_wide` を足して、空白の仮グリフにし、先に折り返す。仮グリフを空白にしないと、残った片側に代替のローマ字（`あ` → `a`）が出る。
- BusyBox は既定で U+02FF より上と全角を `?` にする（シェルの行編集と `ls`）。`busybox.config.sh` で `LAST_SUPPORTED_WCHAR=0` と全角・結合文字を有効にした。musl は `LANG` 未設定でも C.UTF-8。日時・メッセージの日本語化（`MUSL_LOCPATH`）はしていない。
- `~/linux-src32-build` は X11 版の Image のことがある。確認用は `OUT` を別にして `build.sh` を呼ぶ。
- 確認: testbench で UART から `pcgmode 2` と `/dev/tty0` への出力を流し、`--dump-framebuffer` で見た（`--dump-pcg` は非 ASCII が出ない）。**未確認:** GUI での目視、`make-demo-rootfs.sh` の通し実行、`test_busybox.py`。

関連: [[linux-pcgmode]] [[linux-console-charset]]
