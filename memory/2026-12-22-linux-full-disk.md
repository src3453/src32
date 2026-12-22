# CPT32 Linux の全部入りディスク

- `cpt32-linux-tools/full/make-full-disk.sh` が、デモ・X11・CDE・セルフホスト環境・開発用ライブラリを 1 枚の ext4 ディスク（WSL の `~/linux-disk/linux-full.img`、約 1.2 GB）にまとめる。内容と確認済みの範囲は `cpt32-linux-tools/full/README.md`。
- 落とし穴:
  - 既存の `~/linux-src32-disk-build/.config` は defconfig の後の変更を拾わない。cnet0（`CPT32_CNET`、`NETDEVICES`、`PACKET`）が無効のままだったので、`build.sh` が毎回有効にする。
  - フォントの別名（`fixed` など）は小文字、PCF の FONT 名は大文字混じり。大文字小文字を区別して照合すると別名がすべて落ちる。
  - 手で開いたシェルから CDE／Motif のプログラムを起動するには `XLOCALEDIR=/usr/share/X11/locale` が要る。ないと「doesn't know font fixed」や X エラーになる。
  - `startx.sh` は `. startx.sh` で読み込む。普通に実行すると `DISPLAY` が呼び出し元に残らない。
  - testbench で `--dump-audio` なしに音を鳴らすと、サンプルが消費されず WRITEI が I/O error になる。
- 未解決: `dtcreate` は BadValue で終了する。
