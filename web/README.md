# CPT32 WebAssembly frontend

エミュレータ本体（`cpt32` ライブラリ）を `wasm32-unknown-unknown` にビルドし、
ブラウザの canvas 上で CPT32 を動かすフロントエンドです。wasm-bindgen は使わず、
C ABI のエクスポート関数と線形メモリを直接扱います。

## ビルドと起動

```sh
rustup target add wasm32-unknown-unknown
python web/build.py
python web/serve.py
# http://127.0.0.1:8000/
```

`build.py` は次の 3 つを行います。

1. `tinybasic.sol` を `tools/solc` と `tools/asm` で `web/www/tinybasic.wax` に組み立てる（初回のみ）
2. `web/Cargo.toml` を `--release --target wasm32-unknown-unknown` でビルド
3. `cpt32_web.wasm` を `web/www/` へコピー

`--debug` を付けると debug プロファイルでビルドします。

## できること

- 起動時に TinyBASIC を実行。画面をクリックしてキーボード入力（HID usage へ変換）
- `プログラムを開く` から `.bin` / `.wax` を読み込む
- canvas を 60 Hz 相当で進め、VDP のフレームバッファを RGBA8 で描画
- マウス位置・ボタン・ホイールを PeC へ渡す

## 構成

- `src/lib.rs`: エミュレータ 1 台を thread-local に保持する C ABI。
  `cpt32_init` / `cpt32_load` / `cpt32_run_frame` / `cpt32_framebuffer` /
  `cpt32_key` / `cpt32_mouse_*` / `cpt32_peek_u8` など。
- `www/index.html`: ページ本体（canvas、入力、ファイル読み込み）。
- フレームは CPU のパイプライン実装を 1 フレーム分（48000000/60 cycles）実行し、
  `Vdp::framebuffer()` の `get_pixel` で RGBA に変換します。

## 制約

- 音声出力なし（SGU の MMIO はマップするがミックスしない）
- WASM 拡張カード、ディスク、BIOS、JIT、VPU の WGSL GPU パスなし
- CPU はパイプライン固定
- 画面は 320×240 または 640×480（640×240 などの PCG モードを含む）

## ネイティブビルドへの影響

GUI / OS 依存クレート（winit、wgpu、imgui、wasmtime、tokio など）は
`Cargo.toml` の `cfg(not(target_arch = "wasm32"))` 側へ移しました。
wasm32 では `devices::expansion` と `devices::vpu::wgsl` がスタブに置き換わり、
PeC 入力は `connect_pec_input_sync` を使います。
