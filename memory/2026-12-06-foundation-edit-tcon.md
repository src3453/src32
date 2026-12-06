# Foundation のスクリーンエディタ edit と TUI ライブラリ tcon

仕様は `doc/spec_Foundation_edit.md`。GitHub Issue は未作成（作成が権限の自動判定で拒否された）。

- シェルは Ctrl+C で子を kill する。TUI は `FND_CON_RAW_NOBREAK`（`tcon_open` が設定）でキーとして受け取る。モードは全ストリーム共有なので、シェルは子の終了後に必ず `LINE` へ戻す。この行を消すと、異常終了した TUI の後で Ctrl+C が効かなくなる。
- console にスクロール領域はない。`CSI n L/M` は「カーソル行から画面末尾まで」なので、下の状態行を残すスクロールは削除と挿入の2回で行う（`tcon_scroll`）。
- console は右端で即時に折り返すので、右下のセルへ書くと画面がスクロールする。tcon はそこを `CSI K` でしか塗らない。
- 行ごとに `fnd_mem_alloc` しない。libfnd のヒープは全ブロックを走査する first fit で、`fnd_mem_free` も全体を併合する。`editor/buffer.c` は 2 の冪の free list を持ち、読み込んだ行はファイルの塊を借りる（`cap == 0`）。
- 借りた行を短くする編集では、`line_reserve` が現在の長さ以上を確保しないと、コピーがはみ出す。
- 性能の目安（pipeline、80×30）: カーソル移動 1 フレーム、入力 4、1行スクロール 2（約230 byte。全面再描画は約5000 byte）、改行と PageDown は 8〜9。`--dump-uart` で console の出力 byte 列を数えられる（UART に複製されるため）。
- testbench の `--type` の改行は2文字の `\n`。Ctrl／Shift／Alt との組み合わせは `--key`（224／225／226）で送る。8×16 の画面確認は、フォントを `0x10021000` の WAX block で与えて `--dump-framebuffer`。
- 検証: `python -m unittest discover -s foundation/tests/edit`（`FND_MM=nommu` でも通る）、`foundation/tests/console`、`foundation/tests/shell`。
- 未確認: 実機の Tang（ビルドのみ）、GUI エミュレータでの対話操作、実際のシリアル端末、数 MiB のファイルの速度。
