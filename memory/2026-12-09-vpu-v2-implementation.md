# VPU v2（プログラマブルシェーダ）の実装

`doc/spec_VPU.md` §11 が契約。提案書（`doc/spec_VPU_v2_proposal.md`）は取り込んで削除した。決定: 超越関数は表引き＋補間でビット一致、ブレンドは v2 に含める、v1 は v2 基盤で互換（固定機能経路は残さない）、FS に FP16 モード、テクスチャはバイリニア・RGBA8888・ミップ・キューブ、分岐とループはなし。

- **構成**: `fmath.rs`（FTZ 付き binary32 演算、RCP/RSQ/EX2/LG2、FP16 丸め）→ `shader.rs`（デコード・静的検証・4 lane インタプリタ）→ `texture.rs`（VRAM／内部テクスチャ、サンプラ）→ `pipeline.rs`（クリップ、1/16 画素スナップ、top-left、透視補正、quad の FS、Z、ブレンド、RGB555）。`vpu.rs` はコマンドと v1 の組み込み頂点処理。
- **数値の契約**: 固定機能を含むすべての浮動小数点は `fmath` を通す。Rust の `a * b + c` は融合しないが、denormal はホストのまま出るので `ftz` を必ず挟む。除算は `fmath::rcp`（表）で、IEEE の `/` を使うとFPGAと合わなくなる（例外は属性の U8N/S16N と texel の `/255` で、仕様が正しく丸めた除算と定めている）。
- **表**: `tools/vpu/gen_tables.py` が `src/devices/vpu/shader_tables.rs` と FPGA 用 `tools/vpu/tables/*.hex` を作る。EX2/LG2 は libm を使わず 60 桁の Decimal で丸める（プラットフォームで値が変わらないように）。`--check` を `tools/vpu/test_vpuasm.py` が回す。
- **補間は `a0 + p1(a1−a0) + p2(a2−a0)`**: 3 頂点で同じ値（flat の色、定数 UV）が正確に保たれる形。`Σ p_i a_i` にすると丸めで 1 LSB ずれ、flat が 8-bit 化でまだらになる。
- **v1 の描画結果は初版から変わった**（画素中心、top-left、UV の透視補正、RCP 表）。`plane_raster.rs` とその RTL ベクタテストは削除したので、RTL の `vpu_plane_raster.sv` とはもう一致しない。`gpu_timing` のサイクル数は RTL の測定値のまま使い、外接矩形と被覆画素は v2 の規則で数える（`vdp.rs` の flat 三角形のタイミングテストは 121/66 → 100/45）。
- **SET_STATE 2〜6**（カリング、Z、書き込みマスク）は初版では未実装でエラーだった。今は v1 と v2 の両方に効く。SOFT_RESET は描画状態も戻す（シェーダとテクスチャは残す）。
- **VPU はメイン RAM を読まない**: 頂点・インデックス・テクスチャのアドレスはすべて VRAM オフセット。RGBA8888 テクスチャはカラーターゲットと同じ並びで、描いた面をそのままテクスチャにできる。
- **テストの落とし穴**: 同じ深度で 2 回描くと既定の `LESS` で 2 回目が消える。ブレンドの検証では Z テストを止める（`test_vpu_guest.py`）。
- **未対応（別作業）**: Foundation の `/dev/vpu`（`foundation/kernel/vpu.c`）は opcode の許可リストで v2 コマンド（0x20〜0x27）を拒否する。VRAM 範囲の検証を足して通す必要がある。FPGA の RTL は v2 に未対応。Cranelift／WGSL バックエンド（提案書 §9.4–9.5）は未着手。

検証: `cargo test --lib vpu`、`python -m unittest discover -s tools/vpu -p "test_*.py"`（C ゲストの `DRAW_V2` は Clang と `src32_testbench` が必要）、`python -m unittest discover -s foundation/tests/vpu`。
