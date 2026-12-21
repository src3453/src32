# relaxed CPU: IDC の待ち中もデバイスをまとめて進める

計測は `doc/emulator-performance-plan.md` の「IDC コマンド待ち中の relaxed バッチ」。契約は `doc/spec_CPU.md` の `cached-relaxed` の節。

- 症状: ディスクアクセス中だけ relaxed の 2 方式が遅い。原因は `has_pending_dma()`（IDC busy を含む）の間、毎命令 `tick_devices` を回して native の枠を 0 にしていたこと。HALT 中の一括処理（`2026-12-04-idc-dma-bulk.md`）は、CPU が走り続ける場合には効かない。
- 契約: まとめてよいのは `Bus::relaxed_window` が返す範囲だけ。IDC の `cycles_without_event()` が 0 の tick と、DMA がバスを要求する tick、メモリ転送が busy な間は 1 サイクルずつ。`advance_idle_cycles` は締切をまたぐと assert で落ちる。
- BMC の要求ラッチ（`BMC+0x10`）: コマンドか転送が残っている間の tick は「要求なし」をラッチするので、まとめた分は flush で `grant(0)` する。忘れると `idc_halt_bulk` の `CachedRelaxed` が失敗する。
- native コードのメモリアクセスは DMA の危険検出に記録されない。転送中に native が触れたら、その転送ではスピン早送りが DMA ビートを飛ばさない（`native_hazard_epoch`）。これは防御的な措置で、外しても現在のテストは失敗しない。
- 検証: `cargo test --features jit --lib relaxed_ticks`、`--test idc_halt_bulk --test dma_spin_fast_forward --test spin_fast_forward`、CPU の統合テスト、Foundation の disk と shell（`FOUNDATION_TEST_CPU=jit-relaxed`）。
- 残り: 読み続ける負荷はまだ実時間より遅い（PIO の MMIO と DMA ビート）。Linux ドライバ側で DMA を使える要求を増やすことも候補（未計測）。
