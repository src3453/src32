# CGE フェーズ 3・4 と guisrv の検証（2026-12-03、Windows、`4b34933`）

- **`FND_MM=nommu` の `foundation/tests/fb` が 4 件とも失敗する**（`slot in use (-14)`、`FND_E_ADDRESS_CONFLICT`）。最初に失敗するのは `3a3cd3e`（起動モジュールに guisrv、ヒープ 2 MiB）で、直前の `cb0cde6` は通る。fb のゲストと fbdemo は固定アドレス `--origin 0x800000` の非 PIE。スクラッチのコピーでゲストの origin だけを `0xB00000`（stack top `0xF00000`）にすると 4 件通る（fbdemo の origin は同じコマンドから作るので一緒に動く）。物理メモリのどのプロセスが `0x800000` を使っているかまでは確かめていない。未修正。
- 直し方の候補: テストと見本を `--pie` にする。固定アドレスの非 PIE プログラムは nommu で常駐サービスが増えるたびに壊れうる。
- `cargo test --lib` は `cow::tests::rejects_crc_sequence_range_and_base_mismatch` が `src/cow.rs:629` の `remove_file`（NotFound）で失敗する。CGE／GUI の変更は `cow.rs` に触れていない。
- `cge_editor` を Windows で目視確認した（[[cge-phase4b-editor]] の「未確認」を解消）: 表示、エンティティのドラッグとアンドゥ、タイルの描画とアンドゥ、File → Build data.cgp。**タイルの描画はフレームごとのカーソル位置のマスだけを塗るので、速いドラッグでマスが飛ぶ**（`src/cge_editor_ui.rs` の `map_view`。前の位置との間を線で補間していない）。
- この Windows 環境の実行方法: `CLANG="C:/Program Files/LLVM/bin/clang.exe"`、`PYTHONIOENCODING=utf-8`。ホスト C コンパイラがないので `foundation/tests/fs` と libgui のホストテストは skip になる。
