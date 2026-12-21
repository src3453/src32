---
name: linux-console-charset
description: CPT32 Linux の PCG 画面で小文字が +・?・| に化ける原因（SO で罫線文字セット）と対処
metadata:
  type: project
---

PCG 画面（tty0、cpt32con）でバイナリなどを出力すると、以後の小文字が `+` `?` `|` や反転色の `?` になる。

- Linux VT は **UTF-8 モードでも** SO（0x0E）で G1（DEC 罫線文字）へ切り替わり、SI（0x0F）まで戻らない（`vt.c` の `ASCII_SHIFTOUT`）。`ESC ( 0` も同じ結果。上流の挙動で、cpt32con の不具合ではない。
- 対処は `tools/linux/musl/rootfs/etc/profile` の PS1 が毎回 SI と `ESC ( B` を送ること。カーネルは変えない（ncurses が SO で罫線を描くため、SO を無視すると壊れる）。コマンドの実行中に化けた分は次のプロンプトまで残る。
- 化けた字が `+` `|` になるのは、グリフがないときの 6.18 の代替（`ucs_get_fallback`）。
- **別件（未対応）:** cpt32con は unimap を持たない（`do_take_over_console` の後、`vc->uni_pagedict` が NULL）。そのため UTF-8 の非 ASCII 文字は反転色の `?` になる。
- 再現と確認: testbench で UART から `printf '\016' > /dev/tty0`、続けて `--type` で `ls /` を打ち、`--dump-pcg` を見る。
