---
name: linux-pcg-keyboard-console
description: SRC32 Linux の PCG テキストコンソールと PeC キーボードのドライバの設計と落とし穴
metadata:
  type: project
---

Linux カーネル（`~/linux-src32`、WSL Ubuntu）に `cpt32con.c`（consw、PCG mode 1・80x30・内蔵 8x8 フォント）と `cpt32_keys.c`（入力ドライバ）を足した。色は VT の 16 色を RGB222 CLUT（Foundation の con_pcg.c と同じ表）へ対応づける。CLUT は書き換えない。

- **IRQ 3 は UART とイベント FIFO で共有**で、割り込みコントローラは edge だけを見る。keys 側は 50 ms のタイマーでも FIFO を空にし、取りこぼしを救う。UART ドライバは `KEYBOARD_CPT32` が有効ならイベントを捨てない。
- UART の領域（0x80040000、0x40 byte）とイベント FIFO（0x80040030）が重なるので、keys は `devm_ioremap` だけで領域を要求しない。`devm_platform_ioremap_resource` は -EBUSY になる。
- scroll の行移動はバイト offset ではなく行番号で渡す（最初に二重に掛けて VRAM の外へ書き、ioremap の外で Oops した）。
- initramfs では devtmpfs が自動マウントされないので、`/dev/tty0` は build.sh の initramfs list に `nod` で足す。VT のキー入力は前面 VT（tty1）に行き、tty0 はその別名。
- init のシェルは UART と /dev/tty0 を `ppoll_time64` で待ち、入力のあったほうへ答える。出力先を切り替える前に `flush()` する（しないと答えが別の端末へ出る）。
- 5.x と違い 6.18 では `from_timer` は `timer_container_of`。
- **未確認:** cpt32.exe の GUI での目視。カーソル、色、キーリピート、mouse/pad は未対応。
