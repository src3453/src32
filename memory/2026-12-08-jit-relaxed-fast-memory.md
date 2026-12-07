# jit-relaxed のメモリ高速パス（ソフトウェア TLB）

詳細は `doc/cpu-jit-design.md` の「jit-relaxed のメモリ高速パス」、契約は `doc/spec_CPU.md` の relaxed JIT の節。前段は `memory/2026-12-08-jit-relaxed.md`。

- 生成コードが RAM を直接書くと、Bus が通常行う副作用を肩代わりしなければならない。具体的には、値が変わったときにページ世代と `effectful_accesses` を進めること（それぞれ命令キャッシュの無効化とスピン検出が使う）と、ブロックの後に冪等な BMC 状態（`note_native_memory_access`）にすること。DMA 中はブロックを実行しないので、DMA hazard の記録は要らない。
- ソフトウェア TLB の slot は、helper が Bus 経由で実際に成功させたアクセス種別だけを許可する。U モードで領域（nommu）の場合は、1 つの領域がページ全体を覆うときだけ埋める（`SystemState::grants_page`）。境界が中途半端なページはずっと helper を通る。
- U 用の表は `SystemState::translation_epoch` で捨てる。epoch は TLB の fill（追い出される変換があるため）、flush、inval、すべての MTSR で進む。`Vm` の `PartialEq` には入れない（スピン状態の比較を変えないため）。翻訳状態を変える経路を新しく足したら epoch も進めること。
- `BatchContext` と `FastPage` は `#[repr(C)]` で、生成コードは固定オフセットで読む。フィールドの並びを変えるときは、`CONTEXT_*`／`FAST_*` 定数と const assert を合わせる。
- ゲストのメモリはビッグエンディアンなので、ロード／ストアで `bswap` する。LDB／LDH はゼロ拡張。Cranelift の big-endian `MemFlags` は使っていない。
- 計測: Foundation の bench_emu のビジー区間は、cached-relaxed 4091 ms に対して jit-relaxed 773 ms（第 1 段階は 1253 ms）。helper の呼び出しは 4.4 万回（native 1.47 億命令）。次のボトルネックは dispatch（平均 8 命令ごとに Rust に戻る）。
- 検証: `cargo test --release --features jit --test cpu_jit_relaxed --test cpu_vm`、CPU 系の統合テスト、`FOUNDATION_TEST_CPU=jit-relaxed` でシェルテスト（VM と nommu）、`--frames 1200` で `BENCH_EMU 9974D800`。既知の失敗は `cpu_jit` の fallback テスト（831/319）。
