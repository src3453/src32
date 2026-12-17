# IRQ 入力のレベル化と WAIT（#241）

SRC32u（`doc/spec_CPU_u.md`）の前提 A〜F の実装。契約は `doc/spec_CPU.md` §4.6。

- **CPU に IRQ のラッチはない。** `refresh_irq_input` は `irq_pending = level` に更新するだけで、受付（`take_pending_irq`）でも下げない。`IE = 1` の間は `IRET` のたびに再入するので、ハンドラは `IRET` の前に IRQC の source を ACK する。ACK しない旧来のテスト（IRET だけのスロット）は 2 命令の ACK ハンドラに直した。スロットは連続しているので、slot n に `STB R26,[R27]`、slot n+1 に `IRET` を置けば RAM のハンドラは要らない。
- **外部入力 `set_irq_input` もレベル。** パルスで使うテストは、受付後に `irq_enabled()` を見て下げる。Cached/JIT では IRET が 1 サイクルで終わるので、入力を上げたまま `run(1)` すると再入して `pc` がスロットに残る。
- **受付時に IRQC を再サンプルする箇所**: `WAIT` の実行時（`sample_irqc_line`）だけ。他は従来どおり tick で更新する。
- **`WAIT` は `HALT` の bit 0**（`0xFC000001`）。`Instruction::Wait` を scalar と pipeline の両方に足した。実行時にすでに要求があれば何もしない。眠ったあとは `wait_halt` を立て、`accept_pending_irq` が `IE = 0` でも起こす（`wake_from_wait`）。pipeline は `halted_by_commit` を `!self.running` でも絞る。そうしないと no-op の WAIT で fetch を止めてしまう。
- IRQ スロット 16 本はすべて `HALT` で始まる（以前は slot 0 が `INTERRUPT_VECTOR` の値、残りは 0 = NOP で、未設定の IRQ が隣のスロットへ流れ込んだ）。
- B・D・F は仕様だけ（エミュレータには P の `MFSR`/`MTSR` が既にある。SRC32u の `IE = 0` リセットは SRC32u の実装時）。
- 既存の失敗は変わらない: `cow` 1 件、`cpt32` バイナリの 3 件、`strek_smoke`、`tb_load_live`、Foundation の shell 3 件、`foundation/tests/irq` の `cnet_open` 多重定義。

検証: `cargo test --features jit --test cpu_irq_level --test cpu --test cpu_pipeline --test cpu_privilege --test cpu_relaxed --test cpu_jit --test cpu_jit_relaxed --test cpu_atomic`、`python -m pytest tools/asm/test_asm.py`。
