# IDC ディスク転送の一括処理（HALT 中とポーリング中）

- 遅さの主因は、IDC コマンドが active な間、HALT した CPU も毎サイクル `tick_devices` を回していたこと（`!has_pending_dma()` のときしか HALT を飛ばさなかった）。シーク遅延 10 ms ＝ 48 万サイクルも 1 サイクルずつ進めていた。`Bus::advance_halted` が置き換える。CPU 側（`cpu.rs`／`cpu_pipeline.rs` の `run_inner`）はこれを呼ぶだけ。
- 一括実行の境界: DMA 要求なしなら `quiet_cycles`（IDC 締切・タイマー・拡張カード）まで。要求ありは「busy なチャネルが 1 つ」かつ要求がそのチャネルだけのときに限り、`Dmac::bulk_reach`（ステージ済みセクタの最終バイトを動かす操作と転送の最終操作の手前、マップ済みメモリ内）と次のイベントの手前まで。IDC チャネルはセクタがステージされている間は毎サイクル要求するので、1 サイクル＝1 操作になる。
- セクタの最終バイトの操作を含めても実は無害（IRQ は出ず、締切は後続 tick が処理する）だが、保守的に除外している。変異テストで検出されなかったのはこのため。
- BMC の要求ラッチ: 飛ばした strict tick は `grant(0)`（DMA 中は `grant(mask)`+`release`）と同じ状態を残す。以前の idle HALT skip はこれをせず、per-cycle 実行と `BMC+0x10` が食い違っていた（今回 lockstep テストで発見して修正）。cached-relaxed／JIT の遅延 tick はラッチを触らないので `strict=false` で従来どおり。
- スピン早送り: `Dmac::busy_cell` に IDC チャネルも含め、`spin_channel` も IDC を許す。`DmaMark::Active` に `Idc::dma_stage_mark`（完了セクタ数・ステージ可否・abort 要求）を足した。セクタ境界をまたぐ反復は BMC の要求ラッチでもたいてい区別されるが、それに頼らない。IDC WRITE の宛先は DATA なのでハザード判定を省く（ループはメモリを変えていない）。BUSY マスクに入ったことで、IDC チャネルの REMAIN も peek 不可になる（外すと `polled_idc_dma_fast_forward_matches_per_cycle_ticks` の R7 で検出）。
- 検証: `cargo test --test idc_halt_bulk`（HALT 版とポーリング版。全 CPU 方式、`--features jit` でも。基準は `run(1)` の繰り返しで、1 tick ずつなので一括処理も早送りも起きない）、`spin_fast_forward`、`dma_spin_fast_forward`、`cargo test --lib`、Foundation の disk（10 件）と shell（33 件、VM と `FND_MM=nommu`）。
- 測定: `foundation/tests/perf/bench_disk.c` は `foundation/bin/cmd.c` と一緒にリンクし、`-I foundation/bin` が要る。ディスクイメージは実行ごとに書き換わるので、毎回 `foundation.img` をコピーし直さないと結果（ゲスト tick 数）が比較できない（`create-8-small` などが既存ファイルで変わる）。結果は `doc/emulator-performance-plan.md` の 2026-12-04 節。
- 既存の失敗（変更前から）: `cow::tests::rejects_crc_sequence_range_and_base_mismatch`、`--features jit` の `cpu_jit` `fallback_memory_arithmetic_short_mode_and_halt_preserve_cycles`（831/319）。
- 残り: Pipeline は L1 snoop のため Main RAM 宛ての IDC READ を早送りできない（ポーリング時）。Foundation 側（IDC コマンド数の削減、disk キャッシュ窓）は未着手。
