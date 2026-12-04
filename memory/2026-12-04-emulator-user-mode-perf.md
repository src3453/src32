# Foundation の U モードでのエミュレータ高速化（Cached／Pipeline）

詳細と計測は `doc/emulator-performance-plan.md` の「Foundation の U モードでのメモリアクセス経路（2026-12-04）」。

- 計測: `foundation/tests/perf/bench_emu.c`（使い方は同ディレクトリの README）。300 フレームと 120 フレーム（起動のみ）の差がビジー区間。cached-relaxed 18.8 → 39.3 MHz 相当。checksum `BENCH_EMU 9974D800` が前後・CPU 方式で一致すること。合成ループは `cpu_user_bench`。
- プロファイラ: Windows で管理者権限なしなら、`CARGO_PROFILE_RELEASE_DEBUG=1 CARGO_TARGET_DIR=target/prof` でビルドし、SuspendThread＋GetThreadContext＋dbghelp（`SymLoadModuleEx` で exe を明示的に読む）の小さな外部サンプラで関数別に集計できる。通常の release の PDB には関数シンボルがない。`--profile-cpu` は自身のオーバーヘッドが大きすぎて使えない。
- 契約: Cached の命令キャッシュのキーは**物理アドレス**（`fetch_allowed` が `fetch_pa` に残す）。JIT は S モードだけなので仮想＝物理。`Vm` のヒント索引は `PartialEq` から外してある（スピン状態の比較に影響させない）。
- `CpuRegisterBlock::written` はバスからのレジスタ語書き込みで立つ。Cached／Scalar／JIT の CPU 状態を変える経路は必ず `sync_register_block` を伴うこと（debug ビルドの assert が検出する）。
- DMAC の BUSY を変えたら `update_busy` を呼ぶ（`any_busy` を Bus が見て `request_mask` を省く）。
- スピン検出は副作用カウンタが前回と同じときだけスナップショットを取る。仕様（spec_CPU §1.4）の条件は変わらないが、検出は 1 周遅れる。
- 試して見送ったもの: GPR の差分書き戻し（1〜2%）。ablation で効きそうに見えても、同じホストで ±15% 揺れるので交互に複数回測る。
- 既存の失敗（変更と無関係）: `cow::tests::rejects_crc_sequence_range_and_base_mismatch`、`--features jit` の `cpu_jit` fallback（831/319）、strek_*／tb_load_live（known-failures）、`main.rs` の `input_tests::package_*` 2 件はリポジトリ直下のローカル `config.yaml` に `bios:` があると PC が 0xFF000000 になって落ちる。
- 検証: `cargo test --no-fail-fast`（上記以外は通過）、`--features jit` の cpu_vm／cpu_privilege／cpu_select／spin／dma_spin／timing_insensitive_mmio、Foundation シェル 33 件（VM と `FND_MM=nommu`）、`test_foundation_vm_kernel`、`foundation/tests/disk` 10 件。
- GitHub Issue は作成していない（権限で拒否された。下書きは作業報告を参照）。
