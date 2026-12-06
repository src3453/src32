# RTL サイクル測定

`src32-sv`（RTL リポジトリ）の SGC／VPU を Icarus Verilog で動かし、コマンドごとの実行サイクルを数えます。結果はエミュレータの `gpu_timing`（`doc/spec_gpu_timing.md`、`src/devices/gpu_timing.rs`）の根拠です。

```powershell
python tools/rtl-timing/measure_sgc.py --json tools/rtl-timing/results/sgc.json   # SGC のコマンド
python tools/rtl-timing/measure_vpu.py --plane --json tools/rtl-timing/results/vpu.json   # VPU のラスタ（平面方程式）・T&L・状態コマンド。--plane なしは旧 vpu_shaded_raster
cargo test --lib gpu_timing                                                       # 式と JSON の一致
```

- RTL の場所は `SRC32_RTL`（既定 `~/OneDrive/Documents/cpt32_real/src32-sv`）、`iverilog`／`vvp` は `OSS_CAD_SUITE`（既定 `~/Downloads/oss-cad-suite`）。
- `--ack N`（SGC のメモリ応答サイクル）、`--stall P`（SGC の `pixel_ready` を止める割合 %）、`--tex-ack N`（VPU のテクスチャ応答）で理想メモリからずらせる。JSON に残すのは既定（ack=1、stall=0）。
- ケースは `sgc_cases.py`（コマンド列）と `measure_vpu.py`（三角形の大きさ、`run_vpu_geometry.fixtures()` の設定、ライト数の掃引）。RTL を変えたら再実行して JSON を更新し、テストが落ちたら `gpu_timing.rs` の定数を直す。
- `tb_sgc_timing.sv` は FIFO を `run=0` で満たしてから `run=1` にして実行サイクルだけを数える（MMIO の書き込み時間を含めない）。
