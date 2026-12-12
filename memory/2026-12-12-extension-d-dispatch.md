# 拡張 D（DISpatch）と実験用 `dispatch` CPU

仕様は `doc/spec_CPU_dispatch.md`。事前測定は `2026-12-12-vliw-ilp-study.md`。

- `DIS imm16` は opcode `0x26`。実行結果は常に逐次実行と同じで、時間だけが変わる。拡張 D のない CPU は NOP として実行する。`cpu.rs`・`cpu_pipeline.rs`・`cpu_jit.rs` の 3 か所にデコードがある。
- **`CPUID` は R1/R2 に加えて R3 も上書きする**（拡張 D の実行ユニット数、なければ 0）。`CPUID` をまたいで R3 に値を置かない。パイプライン CPU は R3 も forwarding の対象。
- 未定義命令の例には `0x27` を使う（以前テストが `0x26` を使っていた）。
- `dispatch` は Cached インタプリタに発行段（`Cpu::tick_dispatch`）を足したもの。spin fast-forward は無効。`cycles()` は HALT 中も進むので、テストは `running_cycles()` で数える。
- llvm-src32 の出力（`output.a`、`-S`）はコードの番地が数値に解決済みで、後から命令を挿入できない。`DIS` を自動で入れるには `backend.py` 側で出力する必要がある（未対応）。
- 実測（6 カーネル、並べ替えなしで隣の 2 命令を組にする）: 事前測定の 2 幅モデルとほぼ同じ約 1.21 倍。`--data-origin` でビルドし、コードだけを別番地へ移してラベル化する使い捨てスクリプトで測った。
- 検証: `cargo test --test cpu_dispatch`（全 CPU 種の `DIS` と R3 を含む）、`python -m pytest tools/asm/test_asm.py`。
