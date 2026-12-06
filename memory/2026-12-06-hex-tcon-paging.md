# hex を libtcon + ページ読み込みの edit 風エディタにした

- `foundation/bin/hex.c` は `edit` と同じ libtcon 上の TUI。`TCON_COMMANDS` に `hex` を足した（`foundation/boot/build.py`）。tcon を使うコマンドは `--libs tcon` が要る。
- 64 KiB 制限をなくすため、ファイルは全部読まない。1024 byte のページ 8 個の読み込みキャッシュ（`load_page`）と、未保存の変更を持つ昇順の差分表（overlay、4096 byte まで）で表示する。読むときは差分が優先。保存は変更した byte だけを `ST_SEEK`（`fnd_call(file, FND_ST_SEEK, {SEEK_SET, 0, off, 0})`。`fb.h` と同じ形）して書く。`TRUNC` は付けない。大きさは変わらない。
- 差分は元の値に戻した byte を表から外すので、「変更数」と `*` は実際の差分と一致する。Undo は編集の履歴（4096 件）を持ち、保存後も使える（元の値は保存後のディスク内容から取り直す）。
- RAW_NOBREAK のため Ctrl+C はキー。以前は `hex /bin/echo.wax` を Ctrl+C の「ブロックした CON_READ_KEY を中断する」テストに使っていたので、`test_shell.py` の該当テストは `less` に変えた。
- ASCII 欄は U+E000+byte。`tcon_put` は 0x20 未満と 0x7F–0x9F を `?` にするが、私用文字は通り、幅 1 になる（`test_hex.py` のカーソル行の確認）。
- 検証: `python -m unittest discover -s foundation/tests/hex`（Clang と `src32_testbench`。Windows では `CLANG`／`SRC32_TESTBENCH` を設定）。シェルの Ctrl+C テストは `foundation/tests/shell` の `-k ctrl_c`。
- 旧 `hex` の `:` 行コマンド（`E addr v..` など）と `N`/`P`/`G`/`W`/`Q` の 1 文字キーは廃止（edit 風のキーに置き換え）。
