# C コンパイラの Extension F 生成（`--fpu`）

llvm-src32 と chibicc は既定で F 命令を生成し、`--no-fpu` で SoftFloat にする
（2026-12-10 にユーザーの指示で既定を有効にした）。

- llvm-src32 で命令にするかは `fp.native(inst)` が唯一の判定。使う場所は 4 つ:
  ランタイムのリンク（`fp.module_routines`）、到達関数の列挙（`_Module.reachable`）、
  レジスタ割り当て（`calls_out`）、lowering。`reachable` を忘れると動くが
  使わない SoftFloat ルーチンが出力される。
- `llvm.fptosi.sat` は NaN が 0、`FFTS`/`FFTU` は最大値なので `FEQ x, x` でマスクする。
- `-fno-math-errno` がないと `__builtin_sqrtf` が `sqrtf` 呼び出しになり、
  `rt.c` の `sqrtf`（`__SRC32_FPU__` 版）が自分を呼ぶ。
- chibicc のランタイム（`cc.py`、ゲストの `/usr/sdk/lib`）は `--no-fpu` でビルドする
  （`--no-fpu` のプログラムにもリンクされるため。chibicc は `__builtin_sqrtf` も持たない）。
- SoftFloat 経路をテストするときは明示的に `--no-fpu` を渡す。
- 検証: `cd tools/llvm-src32 && python -m unittest test_toolchain.ToolchainTests.test_fpu_replaces_the_runtime_calls`
  （`test_fpu_*` の 3 件と `test_float_*`）、`python -m unittest discover -s tools/chibicc`。
- 2026-12-10 時点で、FPU と無関係に失敗するテスト（変更前の 236f6ac でも同じ）:
  `test_toolchain` の Foundation カーネル系 5 件（多くは `slink_tick` が未定義）、
  `foundation/tests/shell` 3 件、`pika` 4 件、`objview` の `test_flat_shading_option`。
