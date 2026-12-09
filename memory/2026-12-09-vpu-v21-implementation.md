# VPU v2.1 の実装（RGB888 / H / packed FP16 / 8-bit カラー / RGBA16F・32F）

`doc/spec_VPU_v2_1_*_proposal.md` の 3 草案を `doc/spec_VPU.md` へ取り込み、草案ファイルは削除した。実装は `src/devices/vpu/`、アセンブラは `tools/vpu/vpuasm.py`、SDK は `sdk/cpt32`。

## 契約

- `CAPS` は `0xFFF`。bit6 RGB888、bit7 H と VS の FP16、bit8 packed FP16、bit9 8-bit カラー、bit10/11 RGBA16F/32F。
- `SET_STATE` 7 がカラー出力の精度。0=RGB555（既定）、1=RGB888。`SOFT_RESET` と `RESOLUTION` の変更で 0 に戻る。`CLEAR` も同じ精度を通る。
- H は `W0[4]`。`W0[3:0]` は予約。H=1 はソースの DAZ 後と結果の saturate 後に FP16 丸めを掛ける。packed/8-bit では H=0。
- packed FP16 は `r/c/v` の語を raw ビットで読む。`SHADER_UPLOAD` の FP16 精度は適用しない。演算は f64 で厳密に計算して 1 回だけ half へ丸める（`f64_to_f16_bits`）。読み出しは DAZ16、`UPH0/1` は subnormal を含めて厳密に binary32 へ戻す。
- 8-bit カラーは RGBA8（R が上位 byte）。`PK8`/`UP8` 以外の dst は `r` のみ。`TEX8` はテクスチャ命令の 8 個に数える。
- RGBA16F/32F は `SET_TEXTURE` の形式 2/3。RGBA16F は DAZ16、RGBA32F は DAZ。形式 0/1 の整数フィルタ式は変えない。形式 2/3 は §11.6 の binary32 式。
- WGSL 経路は形式 2/3 を使う描画では使わず、CPU 参照実装へフォールバックする（`Texture::format.is_float()`）。

## 落とし穴

- `W0` の予約ビット検査を `& 0x1F` から `& 0xF` へ変えないと H が予約扱いのままになる。逆に `Instr` に `half` を足したら `encode` 側の既定値も忘れず 0 にする。
- packed/8-bit のソースに通常の `read`（FTZ/FP16）を使うと、packed のビット列が denormal として潰れる。`read_raw`/`write_raw` を通す。
- `UPH0/1` の saturate は half ごとではなく binary32 の結果に掛ける。`PKH` は入力の binary32 に掛ける。
- 形式 2/3 の `Texture::rgba8` は GPU アップロード用の 8-bit 変換で、HDR は失われる。GPU 経路を有効にしないこと。
- ゲストテストの `VPU_CAPS` 期待値は `0xFFF`。`src32_testbench` を再ビルドしないと古い CAPS のままテストが落ちる。

## 検証

- `cargo test --lib vpu`
- `python -m unittest discover -s tools/vpu -p "test_*.py"`（Clang と `src32_testbench` があればゲストテストも走る）
- `python -m unittest discover -s foundation/tests/vpu -v`
- ゲストテストを明示的に走らせる例: `CLANG="C:/Program Files/AMD/ROCm/6.4/bin/clang.exe" SRC32_TESTBENCH=target/debug/src32_testbench.exe python -m unittest tools.vpu.test_vpu_guest -v`
