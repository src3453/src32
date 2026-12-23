# CPT32 Web 版

エミュレータ本体（`cpt32` ライブラリ）を `wasm32-unknown-unknown` にビルドし、ブラウザで CPT32 を動かします。CPU は WebAssembly への JIT、VPU（`DRAW_V2`）は WebGPU で動きます。wasm-bindgen は使わず、C ABI の関数と線形メモリを直接扱います。

## ビルドと起動

```sh
rustup target add wasm32-unknown-unknown
python foundation/run.py --disk --build-only   # Foundation のディスク（任意）
python web/build.py                            # --image で別のイメージを指定
python web/serve.py                            # http://127.0.0.1:8000/
```

Foundation のイメージがなければ TinyBASIC だけを起動できます。

`SharedArrayBuffer` を使うため、ページは COOP `same-origin` と COEP `require-corp` のヘッダ付きで配信します（`serve.py` が付けます）。ヘッダか WebGPU がない環境でも動きますが、VPU は CPU で描きます。WASM の固定幅 SIMD と bulk memory に対応したブラウザが必要です。

## 画面

- **本体**: HDD 2 台と FDD 2 台のベイ。ベイを押すかファイルをドロップしてイメージを入れます。ランプは読み出しで橙、書き込みで赤。書き込みはメモリに置かれ、元のファイルは変わりません。`保存` で書き込み済みのイメージをダウンロードします。
- **速度表示と液晶**: 実際に進んだ MHz、CPU の状態、フレームレート、ホストの負荷、最後のディスクアクセス。
- **キーボード**: 画面を選んでいる間だけゲストに渡ります。
- **デバッガ**:
  - CPU: レジスタ、逆アセンブル（行を押すとブレークポイント）、割り込み。停止、1 命令、呼び出しを飛ばす、1 フレーム。HALT 中の 1 命令は割り込みが来るまで進まないので、1 フレームを使います。
  - メモリ（変換後の物理アドレスとメモリマップ）、画像（VPU と SGC の面、テクスチャ、コマンドの記録）、ディスク、シリアル、性能、構成。

`pipeline` はブレークポイントに対応しません。

## 構成

| ファイル | 内容 |
|---|---|
| `src/lib.rs` | マシン 1 台を持つ C ABI |
| `src/debug.rs` | デバッガへの JSON と画像。ゲストに副作用を与えない |
| `www/machine.js` | C ABI の JavaScript 側と JIT のモジュール生成（`JitHost`）。Node でも動く |
| `www/disks.js` | ディスクの遅延読み込みと書き込みの差分 |
| `www/worker.js` | エミュレータの worker。60 Hz の進行、実行制御、問い合わせ |
| `www/gpu.js`, `gpu-link.js` | WebGPU の worker と、エミュレータ側の口 |
| `www/display.js`, `audio.js` | 画面（CRT フィルタは `src/shaders` を共用）と AudioWorklet |
| `www/app.js`, `debugger.js` | ページ |

本体側のブラウザ専用コードは `src/web_host.rs`（import する関数）、`src/cpu_jit_wasm*.rs`、`src/devices/vpu/wgsl_web.rs`、`vram_sync.rs` です。

### WebGPU の同期

ゲストは描画直後に VRAM を読めますが、WebGPU の読み戻しは非同期です。そこで GPU を別の worker に置きます。描いた面は GPU に残し、VRAM のその範囲が読まれる直前（表示を含む）にだけ、エミュレータの worker が `Atomics.wait` で待って読み戻します。命令列の形式は `src/devices/vpu/wgsl_web.rs` の先頭にあります。GPU が失われたら CPU 描画に切り替わります。

GPU の描画は、ネイティブ版の WGSL 経路と同じ近似です。ミップマップと LOD を使わないので、縮小したテクスチャの色は CPU 描画と少し違います。

## テスト

```sh
node --test web/tests/emulator.test.mjs
```

ディスクの差分、JIT とインタプリタの画面一致、ブレークポイントを確かめます。Foundation のイメージがなければ該当するものは skip します。

`python web/serve.py` のあと <http://127.0.0.1:8000/tests/vpu.html> を開くと、同じフレームを WebGPU と CPU で描いて画素を比べます。`gldemo -t` は差 0、`pbrdemo` は差 1 以下、`gldemo` はミップマップの分だけ差が出ます（最大 8）。

速度は `node web/tests/bench.mjs [cpu,...] [frames]` で測ります。`bench_emu` 入りのイメージが要ります（`driver.py` の `--clang` は環境に合わせる）。

```sh
mkdir -p build/web-bench/bin
cp target/foundation-boot/foundation.img build/web-bench/
python tools/llvm-src32/driver.py foundation/tests/perf/bench_emu.c \
  -I sdk/cpt32/include -I foundation/include -O1 --wax4 \
  --import-wal target/foundation-boot/root/lib/fnd.1.wal -o build/web-bench/bin/bench_emu.wax
python tools/fs2/fs2.py put build/web-bench/foundation.img \
  build/web-bench/bin/bench_emu.wax /bin/bench_emu.wax --mode 0x3D
```

## 制約

- WASM 拡張カード、ネットワーク（CNET）、ゲームパッドには対応していません。
- キー入力は `KeyboardEvent.code` を使うので、スマートフォンの画面キーボードからは入力できません。
