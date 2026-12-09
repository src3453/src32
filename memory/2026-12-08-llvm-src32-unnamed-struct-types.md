# llvm-src32: Clang 21 の番号付き無名構造体型 (`%0 = type {...}`)

- Clang 21 は identified だが名前のない構造体型を `%0 = type { ... }` と出す（pika のビルドで発生）。llvmlite は `struct_types` の名前を `''` にし、`str()` は `%"type 0x..."` というポインタ由来の名前を返す。`get_struct_type("0")` は失敗する。
- `tools/llvm-src32/data.py` の `parse_type` は `%N` を「無名 identified 型の N 番目（module 内の順序）」として引き、companion module 用の型定義も `%N` に書き戻す（`_unnamed_struct_types`、`_struct_definitions`）。リテラル構造体 `{ ... }` は `%"type ` で始まらないので対象外。
- 症状: `llvm-src32: error: unknown LLVM type %0`。切り分けは `driver.py --emit-llvm` で .ll を出して `grep '^%[0-9]* = type'`。
- 同時に `tools/chibicc/main.c` の host ビルドで `ptrdiff_t` が未宣言（macOS）だったため、キャストを `int` に変えた。
- 検証: `python foundation/run.py --build-only -j 10` が通ること。`test_toolchain` は `SRC32_TESTBENCH` が必要で今回は未実行。
