# SRC32 Extension a（アトミック命令）の実装

Issue #225。仕様は `doc/spec_CPU.md` §4.9、演算は `src/cpu_atomic.rs`（全 CPU 種別で共有）、
検査は `SystemState::translate_atomic`、テストは `tests/cpu_atomic.rs`。

- パイプラインの IRQ 受付は MEM/WB を捨て、その命令から再実行する。MEM を終えた
  アトミックがある間は受け付けない（`accept_pending_irq`）。この条件を外すと
  `interrupts_never_repeat_an_update` が `AADD` の二重加算で落ちる。
- 同じ理由で、MEM を終えた `LD`/`ST` も IRQ で再実行されうる（コードを読んだだけで未確認）。
  RAM では害がないが、副作用のある MMIO では二重アクセスになる。
- 命令表は `src/cpu_atomic.rs`、`tools/asm/asm.py`、`tools/asm/disasm.py`、
  `tools/solc-rs/asm/src/asm.rs`、`foundation/bin/disasm_core.h`。
- JIT は変換せず Cached で実行する。llvm-src32 は生成する
  （`2026-12-10-llvm-src32-atomics.md`）。chibicc はまだ生成しない。
- 割り込みのテストで `run()` だけに頼ると、IRQ が `HALT` 直前に届いたとき起床しない。
  `tick()` を回し、`HALT` を 2 つ並べる。
- `set_jit_tier_thresholds` は feature `jit` のときだけある。テストで呼ぶときは `#[cfg]` を付ける。
- 2026-12-10 時点で `cargo test --lib` の `cow::tests::rejects_crc_sequence_range_and_base_mismatch`
  は変更前から失敗する。
