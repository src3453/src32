# 8x16コンソールの全角フォントをBMP全体へ（ディスク + LZMA）

- 8×16のコンソール全角フォントは JIS X 0208 + U+FFFD だけだった（約220 KB、イメージ埋め込み）。BMP全体は字形入りが63,471個で約2 MiBあり、FNDBOOT の上限（2 MiB）を超えるため埋め込めない（19,734字を足しただけで2,337,048 byteになり失敗）。
- そこで `/lib/unifont.lzb` をディスクに置く（`foundation/boot/wide_font.py` の `write_lzma_blocks`、ビルドが `root/lib` へ出す）。1024 code unit（32 KiB）ごとに独立した LZMA-Alone ストリームで、約640 KB。全体を1ストリームにすると約540 KBだが、展開が約4.5億命令かかり、コンソールが数秒止まる（既存テストも間に合わない）。ブロック単位の遅延読み込みなら、表示する文字のブロックだけで1ブロック約700万命令。
- コンソール側は `services/console/con_wide_disk.c`（`CON_WIDE_DISK` 定義時だけ。Tang と UART 専用では使わない）。`con_wide_has` が内蔵の JIS 集合にない U+00A0以上（私用領域 U+E000–U+F8FF は PCG 字形用なので除外）で `con_wide_load_block` を呼ぶ。fs は `fnd_fs()` が `svc_lookup("fs")` で得る（console は `FND_CAP_SVC` を持つ）ので、fs の起動前は開けず、その場合は次の文字で再試行する。壊れたブロックは `BAD` にして再試行しない。
- Python の `lzma.FORMAT_ALONE` はヘッダーの展開サイズを「不明」（全 0xFF）で書く。`write_lzma_blocks` が正しい値へ書き換える。コンソールはサイズが一致しないブロックを拒否する。
- ホストの `foundation/tests/console/host.c` は `con_wide.c` だけを取り込み、ディスク読み込みは含まないので、内蔵の集合（€ は `?` のまま）を確かめる。ディスク経由は guest の `test_whole_bmp_from_disk_in_8x16`（ハングルと é の字形と pixel）。
- 半角幅の字形（é など）も2セル幅で出る（Unifont の16×16スロットの左半分に描かれ、右半分は空白）。1 byte 用字形領域（0x21000）は設定済みフォントを保持する契約なので触らない。
- 検証: `python -m unittest discover -s foundation/tests/console`、`foundation/tests/disk`。
