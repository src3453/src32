# CPU 対 VPU のマンデルブロ集合（ベアメタル C）

同じ 320×240・最大 63 回反復の画を 3 通りで描き、時間と画素の違いを比べます。

| 表示 | 計算 |
|---|---|
| CPU | Q12 固定小数点（LLVM ツールチェーンに浮動小数点がないため） |
| VPU FP32 | `shaders/mandel.fsh`（VSIv2 の `loop` / `brkge`、`doc/spec_VPU.md` §11.14） |
| VPU FP16 | 同じシェーダを FP16 モードで登録（仮数 10 bit、§11.4） |

ビューは全体図と `-1.76` 付近の 20 倍拡大の 2 つで、交互に描きます。各ビューで結果の表を 5 秒出したあと、3 枚の画を順に切り替えます。

## ビルドと実行

リポジトリルートから。Clang が必要です（`CLANG` か `--clang`）。

```sh
python examples/vpu-mandelbrot-c/build.py
cd target/vpu-mandelbrot
cargo run --release --bin cpt32 -- vpu_mandelbrot.wax
```

ビルドは出力先に `gpu_timing: rtl` だけの `config.yaml` を作ります（既にあれば変えません）。**エミュレータは既定では VPU の描画を一瞬で終える**ので、このモデルなしでは VPU の時間は意味を持ちません。ヘッドレスなら同じディレクトリで次を実行します。

```sh
src32_testbench vpu_mandelbrot.wax --allow-running --frames 2300 --cpu cached-relaxed --dump-uart uart.txt
```

## 測定結果

2026-12-10、Windows 11、Radeon RX 7600 の PC、`src32_testbench --cpu cached-relaxed`、`gpu_timing: rtl`、`vpu.gpu` は無効。

| ビュー | | CPU | VPU FP32 | VPU FP16 |
|---|---|---:|---:|---:|
| 全体 | モデル時間 | 1782 ms | 304 ms | 304 ms |
| | FP32 と違う画素 | 1163 | – | 1382 |
| 拡大 | モデル時間 | 1193 ms | 206 ms | 206 ms |
| | FP32 と違う画素 | 4043 | – | 6812 |

- モデル時間（48 MHz の PeC タイマ）で VPU は CPU の約 5.7〜5.8 倍です。**VPU の `DRAW_V2` の時間は RTL がないため仮定値**（`doc/spec_gpu_timing.md`）で、実機の値ではありません。
- モデルは精度を区別しないので、FP16 で速くはなりません。
- 画面の `host ms` は実行している PC の実時間で、エミュレータの速度を表すだけです。
- 全体図では FP16 の違いは境界付近に散る程度ですが、拡大図では画素の座標と反復値が量子化されて、輪郭がブロック状になります。
- FPGA（Tang Console 138K）は VSIv2 を実装していないので、このデモは実機では動きません。
