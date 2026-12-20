---
name: linux-idc-boot-sector
description: IDC ディスクから Linux を起動するブートセクタ（tools/linux/boot）の設計と落とし穴
metadata:
  type: project
---

`tools/linux/boot/boot.a`（512 byte、署名 55AA）が BIOS から LBA 0 として起動し、Image（raw、0 から実行）を DMA で 0 へ読んで `JR R0` する。ディスクは `mkdisk.py`（LBA0 ブートセクタ、LBA1 ヘッダ `LNXB`、LBA2 から Image）。`run.py --bios --disk linux.img` で testbench の BIOS 経由起動。scalar／cached／pipeline で `Run /init` まで確認、Issue は作っていない。

- **自分自身の退避**: Image も 0 に置くので、先頭で自分を 0x00F00000 へ 128 word コピーしてから読む（分岐は PC 相対、`JR` だけ絶対）。このため Image は 0x00F00000 byte 以下、RAM は 16 MiB 以上が前提。
- **1 回の DMA で全体を読む**: IDC の SECTOR_COUNT は 8,388,607 まで。DMA の書込みは cached CPU の命令キャッシュ（RAM 世代）を無効化するので、0 番地の古い命令は残らない。JIT は未確認。
- stage1（Foundation）と違い、カーネルへ渡すのは R1＝drive、R2＝0 だけ。DTB は Image に組み込み済みで、head.S は R1 を読まない。BMC の MAIN_RAM_SIZE は head.S が直接読む。
- 失敗は HALT で R1 = 1 ヘッダ読込み／2 ヘッダ検査／3 イメージ読込み（IDC ERROR）。画面表示はない。
- **未確認**: FDD 媒体、slot 0 以外、実機、ブート後の ext2 など rootfs の別 slot 運用（`--pad-mib` で余白は作れるが、Image の後ろにパーティションを置く規約は未定）、JIT。
