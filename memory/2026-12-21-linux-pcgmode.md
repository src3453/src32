---
name: linux-pcgmode
description: CPT32 Linux の pcgmode コマンドと cpt32con の実行時モード切り替え（40/80 列、8x16）の設計と落とし穴
metadata:
  type: project
---

`pcgmode [0|1|2]`（`tools/linux/init/pcgmode.c`）は Foundation の `mode` 相当。0=40x30 8x8、1=80x30 8x8（既定）、2=80x30 8x16。VDP の SCREEN_MODE は 0/1/3 に対応する。実体は `cpt32con.c` の platform device 属性 `mode`（`/sys/bus/platform/devices/80000000.display/mode`、0〜2）で、書くと全 VT を `vc_resize` して再描画する。

- **`con_scroll` が true を返すと VT コアは自分の screenbuf をスクロールしない**（`vt.c` の `con_scroll`）。以前のドライバは screenbuf が古いままで、再描画（モード切替、VT 切替）が古い文字を出した。`cpt32con_scroll` で screenbuf も動かすようにした。
- 8x16 のフォントはカーネルの `font_vga_8x16`（`FONT_8x16` を Kconfig で select）を VRAM 0x21000 へ、**最初に 8x16 へ切り替えるとき、その 4 KiB がすべて 0 の場合だけ**書く（`CONFIG_CPT32_CONSOLE_LOAD_FONT`、既定 y。n ならカーネルは書かない。`pcg.font_8x16` などで入っているフォントは保つ）。DTS の VRAM を 0x4000 → 0x22000 に広げた（fb は 0x10100000 で重ならない）。
- 同じ列数のまま（1↔2）では `vc_resize` が何もしないので、可視 VT は明示的に再描画する。
- `console_struct.h` を使うには `linux/tty.h` と `uapi/linux/kd.h` を先に include する。
- `make-demo-rootfs.sh` を `OUT=...` 付きで起動すると、子の `build.sh` も同じ `OUT` を使い、カーネルが `OUT` に作られる。既定のまま実行する。
- 確認: testbench で `pcgmode 0/2` を UART から打ち、`--dump-pcg`（40 桁で折り返す／80 桁）と `--dump-framebuffer`（640x480 で 8x16 の字形）を見た。**未確認:** GUI での目視、`stty size` の更新、1 から 0 へ切り替えた直後の長い行の表示。

関連: [[linux-pcg-keyboard-console]]
