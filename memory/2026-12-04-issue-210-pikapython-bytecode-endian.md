# PikaPython の埋め込み bytecode はリトルエンディアンだった (#210)

- 原因: `PIKA_PYTHON` の下の手書き `uint8_t` 配列 17 個が、命令部のサイズ、定数プールのサイズ（u32）と `InstructUnit.const_pool_index`（u16）を LE で持っていた。VM はネイティブに読むので、SRC32 では添字、`len`、`for` などが `0x80060001` になる。
- `foundation/lib/pika/bytecode_endian.py` が変換と検査（`--check`）をする。vendor を直接書き換える方式で、上流更新後に再実行する。配列の形が合わないとエラーで止まる。実行時に生成される bytecode はネイティブ順なので、ローダー側で一律に入れ替えない。
- 推定（未確認）: [[pikapython-foundation]] の `obj_runMethodArg0` の回避（引数なし dunder の直接呼び出し）も同じ原因だった可能性がある。回避は残している。
- `foundation/tests/pika` の `PikaTests` は `ShellTests` を継承するので、モジュール全体を指定するとシェルのテストも全部走る。Pika だけならテスト名を指定する。
- 組み込み呼び出しが遅い（#211）ので、1 本のスクリプトに詰めるとカーネルの停止時刻（10 秒）で途中の行から出なくなる。fault と間違えない。
- リスト内包表記の失敗（#213）は、この修正の前から同じ。
