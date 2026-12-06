# シェルのパイプと more／less

- シェルの `|`（`foundation/shell/shell.c` の `run_pipeline`）は pipe サービス（`svc_lookup("pipe")`、`FND_PIPE_OPEN` を 2 回）の端を各段の STDIN／STDOUT にして全段を同時に spawn する。シェルは段を起動するたびに自分の端を閉じる（閉じないと EOF／EPIPE が起きない）。`$?` は最後の段、Ctrl+C は `child_procs[]` の全段を kill。組み込みは段にできない（`not supported`）。nommu ではスロット 1 つなので 2 段目が起動できない。
- `run_program` を `spawn_program`／`wait_program`／`after_programs` に分けた。`argv[0]` は引数バッファの再利用で消えるので、段の名前（fault 報告用）は `names[]` に写す。
- `cat` は引数なしで STDIN を読む（STDIN がコンソールなら従来どおり usage）。パイプの受け手の最小限。`hexdump -`、`more`、`less` も STDIN を読める。
- `more.c` が本体、`less.c` は `PAGER_LESS` を定義して include するだけ（build.py はコマンド名ごとに `bin/<name>.c` を探すため）。入力は全部メモリに読み（128 KiB／32768 行）、前進は下へ追記、後退は画面を消して描き直す。STDOUT がコンソールでなければ cat と同じ。キーは CONSOLE から読むのでパイプの途中でも対話できる。
- テストの `screen()` に渡す文字列の改行は Python 文字列の `\\n`（バックスラッシュ + n）で、実改行を渡すと testbench が `--type: no key` で落ちる。
- 確認: `python -m unittest discover -s foundation/tests/shell -k test_pipes -k test_more`（Windows は `CLANG` と `SRC32_TESTBENCH` を指定）。37 件すべて通過。
