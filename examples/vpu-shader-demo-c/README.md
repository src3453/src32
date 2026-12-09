# VPU v2 カスタムシェーダーデモ（ベアメタル C）

VPU v2（[`doc/spec_VPU_v2.md`](../../doc/spec_VPU_v2.md)）のプログラマブルパイプラインを C ゲストから使うデモです。シェーダは `shaders/` の vpuasm 形式アセンブリで、ビルド時に `tools/vpu/vpuasm.py --format c` で C の初期化子にして取り込みます。

毎フレーム 3 パスを描き、カラー面を 2 枚使ってダブルバッファします（[`doc/spec_VPU.md` §5.3](../../doc/spec_VPU.md)）。

| パス | シェーダ | 見どころ |
|---|---|---|
| 背景 | `plasma.vsh` / `plasma.fsh` | テクスチャなし。`v0.xy`（画素座標）に `frc`・`mad`・`abs` だけで作るプラズマ |
| 球 | `blob.vsh` / `toon.fsh` | VS が法線方向へ進行波で膨らませ（`smoothstep(三角波)`）、FS が 4 段のセル shading・山谷の色補間・リム光 |
| リボン | `ribbon.vsh` / `ribbon.fsh` | トライアングルストリップを VS で波打たせ、`SET_BLEND` の ONE+ONE で加算合成 |

## 設計上の注意

- **LLVM ツールチェーンは浮動小数点演算を持ちません。** CPU は固定小数点で計算し、`q(v, shift)` で binary32 のビット列にして VPU へ送ります。浮動小数点の計算は全部シェーダ側です。
- **定数バンクは同じステージのプログラムで共有です。** プログラムごとにレジスタ範囲を分け（VS: ブロブ c0〜c10、リボン c20〜c22、プラズマ c40 など）、変わらない値は起動時に一度だけ設定します。
- VS の行列（c0〜c3）は CPU が Q15 で作ります（回転 → カメラ → 透視を 1 つにまとめた行）。
- 頂点・インデックスは VRAM `0x700000` 以降へ通常のストアで書きます（big-endian）。ダブルバッファの 2 枚目は `0x784000`。

## ビルドと実行

リポジトリルートから。Clang が必要です（`CLANG` 環境変数か `--clang`）。

```sh
python examples/vpu-shader-demo-c/build.py
src32_testbench target/vpu-shader-demo/vpu_shader_demo.wax --allow-running --frames 40 --dump-framebuffer frame.ppm
cargo run --release --bin cpt32 -- target/vpu-shader-demo/vpu_shader_demo.wax
```

BIOS のない config のディレクトリから実行します。`VPU_CAPS` にシェーダとブレンドがないエミュレータでは、境界色を変えて止まります。
