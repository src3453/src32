# CPT32 を wasm32 + ブラウザで動かす

`cpt32` ライブラリを `wasm32-unknown-unknown` にビルドし、`web/` の独立クレート
（`cpt32-web`、cdylib、wasm-bindgen なし）から canvas に描画する。

## 契約・落とし穴

- GUI / OS 依存クレートは `Cargo.toml` の
  `[target.'cfg(not(target_arch = "wasm32"))'.dependencies]` に置く。
  `imgui-sys` は wasm で `clang++` を要求して落ちる。`winit` / `wgpu` / `tokio` /
  `wasmtime` / `gilrs` / `socket2` も wasm ホストでは使わない。
- `lib.rs` は wasm で `cge`、`music`、`devices::pec::serial`、`devices::vpu::wgsl`、
  `devices::expansion` を差し替える。`bus.rs` と CPU の公開シグネチャが
  `ExpansionCardDebugInfo` / `ExpansionUiItem` / `ExpansionUiEvent` を参照するため、
  `expansion_wasm.rs` は型と定数だけのスタブにする（中身は空でよい）。
- `rand` は getrandom 0.4 の wasm バックエンド（`wasm_js`）が必要になるので
  wasm では依存から外し、`rng.rs` の TRNG は固定シード xorshift にフォールバックする。
- PeC の `connect_pec_input` は tokio スレッドを起動するので wasm では使わない。
  既存の `connect_pec_input_sync` がそのまま使える。
- `Vdp` はフォントをファイルからしか読めなかったので
  `load_pcg_font_bytes` / `load_pcg_font_8x16_bytes` を追加した。
- TinyBASIC は `tinybasic.sol` から build 時に WAX へ組み立てる。
  リポジトリの `*.bin` / `*.wax` は .gitignore 対象なので、生成物を
  `include_bytes!` で焼き込まない。
- `cargo build --target wasm32-unknown-unknown --lib` は通っても、
  `cargo check --all-targets` はバイナリ側の `cpt32::` 参照を見る。
  `src/monitor.rs` は lib のモジュールではない（main.rs の `mod monitor`）。

## 検証

- wasm コア: `cargo check --target wasm32-unknown-unknown --lib`
- ネイティブ回帰: `cargo check --all-targets`
- エンドツーエンド: `python web/build.py` → `python web/serve.py` →
  Chrome headless（`--remote-debugging-port=9222`）+ CDP で
  `globalThis.cpt32Ready` を待ち、`Input.dispatchKeyEvent` で
  `print 1+2` + Enter を送り、PCG テキストプレーン
  （`0x8000F003` モード、`0x10000000` 以降、`cpt32_peek_u8`）に `3` が出ることを確認。
- 注意: `src32_testbench --dump-framebuffer` は PCG フォントを読み込まないため、
  文字画面のピクセル比較には使えない（文字プレーンの比較なら可）。
  グリフは VRAM `0x1000_0000 + 0x20000 + code*8 + row` と照合できる。
