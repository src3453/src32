# rvemu: 外部の riscv_em を Foundation に載せて Buildroot Linux を起動する

手順と仕様は `tools/riscvem/README.md`。riscv_em は GPL-3.0 なのでソースもパッチもリポジトリに入れない（利用者の指示）。差し替えが必要な部分は `rvemu_foundation.c` に自前で書き、`build.py` の SOURCES から上流のファイルを外す。

## 落とし穴

- **エンディアン**: SRC32 は big-endian。ゲスト RAM は 4 byte ごとに反転して持つ。上流は `len` byte のホスト整数で読み書きする。`pmp.c`、`clint.c` は little-endian 前提。
- **上流の `uart_8250.c`**: 読み出しで `rv_uint_xlen` を書き（`lb` の 1 byte 変数をあふれる）、送信割り込みが再開しない。自前の 16550 に置き換えた。
- **割り込みを数命令おきにだけ見ると Linux が固まる**: アイドルループは WFI の後の数命令だけ割り込みを許可する。`mip & mie` が非 0 の間は毎命令 `rv_core_process_interrupts` を呼ぶ。
- **WFI の時間飛ばし**: 次のタイマーが遠い場合にまったく飛ばさないと、`getty` の短い sleep の後が進まず login が出ない。
- **OpenSBI は RVC つきで作られる**: Buildroot の ISA 指定は OpenSBI に渡らない。`BR2_TARGET_OPENSBI_ADDITIONAL_VARIABLES` で `PLATFORM_RISCV_ISA` を指定する。
- Buildroot は `$(O)` を残すと OpenSBI の payload を作り直さないので、`build.sh` は毎回 `opensbi-rebuild` する。
- ホストに flex／bison がなくても、Buildroot の `host-flex host-bison` で kernel の `allnoconfig` ができる。WSL では Windows の PATH を外す。
- llvm-src32 で作ったユーザープログラムの関数アドレスと pcprof の記号の対応には、実行時の読み込み位置が要る（`pcprof.py foundation` はカーネル専用）。

## 調べ方

移植層を PC（little-endian）でネイティブに組むと約 100 倍速く、起動の不具合を調べやすい。`^ 3u`・`^ 2u` の反転、イメージの `bswap32`、`len` byte の並べ替えを無効にし、`foundation/*.h` を stdin を読むスタブにする。ただし**バイト順の確認にはならない**ので、最後は `src32_testbench` で確かめる。

## 検証

`SRC32_RISCV_EM_SOURCE=… SRC32_NEWLIB_SOURCE=… python -m unittest discover -s foundation/tests/rvemu -v`

## 性能

MMU なしの小さなプログラムで約 35 KIPS（RISC-V 1 命令 ≒ SRC32 1,200 命令）。Linux の起動は testbench（cached-relaxed）で login まで約 50 分（CPT32 の時間、frame 175,000〜190,000 の間）、実時間は 215,000 frame で約 2.7 時間。getty より前に `--type` した文字は捨てられるので、`root` は frame 190,000 以降に打つ。pcprof では `rv_core_run`、`rv_call_from_opcode_list`、`pmp_checked_bus_access`、`memcpy` が上位。上流にパッチを当てない限り大きくは縮まらない。JIT 版 testbench はこの負荷では速くならなかった（ログ出力を含む 1 回の測定）。
