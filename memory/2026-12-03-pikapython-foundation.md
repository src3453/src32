# Foundation への PikaPython 1.14 移植

- PikaPython は `foundation/lib/pika/vendor/pikapython/` に MIT のまま収録する。Foundation 側の HAL・libc・WAL バインディングは `foundation/lib/pika/` に分け、上流の `src/` と `PikaStdLib/` を直接編集しない（例外は下記の移植バグ）。
- `/lib/pika.1.wal` の API は `foundation/include/foundation/libpika.h`、ABI は `foundation/lib/pika/pika.exports`。コマンド `/bin/pika.wax` は `pika_run_file` / `pika_shell` を呼ぶだけに保つ。
- 上流 1.14 の `fast_itoa` は 2 桁テーブルがリトルエンディアン前提で、SRC32 では 1 が "0" になる。`PikaObj.c` の実装を数字直接出力へ置き換えた。`fast_atoi` の数値テーブルは対象外。
- `pika_platform_malloc` は `fnd_mem_alloc(size + 8)` の 8 バイトヘッダ付きで返し、ペイロードを 0 初期化する。PikaPython のパーサは未初期化バッファを C 文字列として読むため、この 0 初期化は必須。
- ネイティブの引数なし dunder（`__del__`、`__str__`）は `obj_runMethodArg0` で `pika_runFunction0_ex` のバイトコード経由にすると SRC32 で `args_getBuff` の不正ポインタ（0x80060001）に落ちる。`argType_isNative` なら `methodArg_getPtr` で直接呼び、`@rt` を回収してメソッド引数を解放する。これを `PikaObj.c` の `obj_runMethodArg0` に置いたので、個別の `__del__` 特例は不要。
- `PIKA_WEAK` は空。`pika_platform.c` は上流フォークで、`pika_hal.c` が上流の弱い既定実装を明示的に置き換える。`PIKA_EXEC_ENABLE=0`、`PIKA_EVENT_ENABLE=0`、`PIKA_POOL_ENABLE=0`、`PIKA_ARG_CACHE_ENABLE=0` などは `pika_config.h` で固定。
- `pika` コマンドのスタックは 128 KiB。`foundation/boot/build.py` の `program(..., stack=...)` を使う。既定の 16 KiB ではパーサ／VM の再帰に足りない可能性がある。
- 検証: `python -m unittest foundation.tests.pika.test_pika -v`。起動ディスクをビルドし、`/pika_test.py` を書いて `pika /pika_test.py` と REPL を PCG 画面で確認する。テストは `STOP_TICKS=1000` と `FRAMES=660` の既存シェル設定を使うため、REPL の `exit()` は frame 500 までに送る。
- 手動で `src32_testbench` を使うときは、`--stop-ticks` を `--frames` より短くしないと最後の R1=42 検査で panic する。`--frames` は 60 Hz、stop ticks は 100 Hz の目安。
- `open(path, mode)` は 2 引数。`print(list)` / `print(dict)` はネイティブ `__str__` を通るため、上記の直接呼び出し修正がないと落ちる。
