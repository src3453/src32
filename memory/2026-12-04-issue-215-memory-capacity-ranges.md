# メモリ容量の範囲（Main RAM 16〜256 MiB、VRAM 4〜128 MiB）

- `config.yaml` の範囲は `src/memory_config.rs` が検査する。`foundation/run.py`（`--ram-mib`）と `foundation/launcher.py` も同じ Main RAM の範囲を持つので、変えるときは 3 か所と仕様（`doc/spec.md` §2.4 ほか）を一緒に直す。
- `connect_ram_with_size` などのバス API は範囲を検査しない。範囲は設定の契約。
- VRAM が 4 MiB より大きくても、SGC の SAT は先頭 4 MiB 内に限る（`sgc.rs` の `VRAM_SIZE`）。
- RTL（src32-sv）はこの変更の対象外。
- 検証: `cargo test --lib memory_config`、`python -m unittest discover -s foundation/tests/shell -k free`（`src32_testbench` と Clang が必要）。
- Windows（日本語ロケール）では `foundation/tests/launcher` の 2 件がこの変更と無関係に失敗する（モジュール説明の文字化け）。
