# SRC32 Extension F（単精度 FPU）の実装

GitHub Issue は未作成（作成が権限で拒否された）。仕様は `doc/spec_CPU.md` §4.7、
演算は `src/cpu_fpu.rs`（全 CPU 種別で共有）。

- EXTR（op `0x39`）のレジスタ欄は通常の R 形式と位置が違う
  （`rd` は bit 19..15、`rs1` 14..10、`rs2` 9..5、`rs3` 4..0）。
- 未定義の `op2` と、使わないレジスタ欄が非 0 の語は不正命令。
- ホストの `f32` に任せられない所は 3 つ: NaN は `0x7FC00000` に置き換える
  （`FABS`/`FNEG` は除く）、`FFTS`/`FFTU` の NaN は最大値（Rust の `as` は 0）、
  `FMIN`/`FMAX` は `-0 < +0`。
- パイプラインのソースは 3 本（`FMAD`）。命令を足すときは `decode_id` と
  `id_sources` の両方を直す（`hazard_tests` が食い違いを検出する）。
- JIT は F 命令を変換せず、`supported()` から外して Cached で実行する。
- 命令表は `src/cpu_fpu.rs`、`tools/asm/asm.py`、`tools/asm/disasm.py`、
  `tools/solc-rs/asm/src/asm.rs`、`foundation/bin/disasm_core.h` にある。
- コンパイラ（llvm-src32、chibicc）はまだ F 命令を生成せず SoftFloat を使う。
- CPUID の値は scalar 系 `0x37F`、pipeline `0x7FF`。`tests/cpu_jit.rs` には
  古い期待値 `0x13F` が残っていた（`--features jit` を付けないと走らないため）。
