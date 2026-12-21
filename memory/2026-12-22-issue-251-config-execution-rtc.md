# config.yaml の CPU 実行モード・タイムスライス・RTC 設定 (#251)

- `cpu.execution` / `cpu.time_slice_ms` は GUI のホストループの設定なので `src/main.rs` で読む。CLI が優先。`src32_testbench` は使わない（常に正確なサイクル数）。
- `rtc.source` / `rtc.start` はマシンの状態なので `AnyCpu::new_configured` が `Bus::configure_rtc` で適用する。GUI・monitor・testbench すべてに効くため、手元の `config.yaml` に `source: realtime` があると testbench の結果が非決定的になる。
- `new_configured` より前に `connect_pec_timer_rtc`（`connect_pec`）で RTC を接続しておくこと。後から接続すると設定は無視される。
- `tools/cpt32-launcher` は GUI 起動時に必ず `--cpu-execution` と `--cpu-time-slice-ms` を渡すので、設定 YAML を読むときに `cpu.execution` / `cpu.time_slice_ms` を画面へ反映している。プロファイルに保存した値はプロファイル側が優先。
- 確認: `cargo test --lib rtc`、`cargo test --bin cpt32 cpu_`、`python -m unittest discover -s tools/cpt32-launcher`
