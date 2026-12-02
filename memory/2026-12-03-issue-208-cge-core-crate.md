# CGE コア `sdk/rust/cge`（フェーズ 0〜2 の土台、Issue #208 の続き）

- `sdk/rust/cge` はハードウェアに触らない `no_std` クレート。`#![cfg_attr(not(test), no_std)]` でテストだけ std を使う（`f64` の正解値との比較のため）。実行: `cd sdk/rust/cge && cargo test`（ホストで動く。CPT32 向けのビルドとサイズ・速度の計測＝フェーズ 0 は未実施）。
- 内容: `Fx`（16.16）、`trig`（1024 分割の表＋線形補間、CORDIC の `atan2`）、`vec`、`mat`（行優先・列ベクトル、VPU と同じ）、`float`（`Fx`→binary32 を整数演算だけで）、`pack`（`CGP1`）、`entity`（世代付き）、`collide`（AABB・円・球・一様グリッド）。
- `src/tables.rs` は Python で生成した定数表（sin 1/4 周期 257 点、atan(2^-k) 16 点）。手で直さない。
- **sin/cos の誤差は約 2 LSB（< 3e-5）**。表の丸め 0.5 + 補間の `>>6` の切り捨て 1 + 線形補間誤差。最初 2e-5 で書いて落ちた。精度を上げるなら補間を丸めに変える。
- `float::fx_to_f32_bits` は全 `Fx` ではなく代表値＋乱数 20 万点を `as f32` とビット比較している。最近接偶数丸めと繰り上がり（仮数 24 bit 超 → 指数 +1）が肝。
- `Grid::pairs` は同じ組が複数セルに現れるので、ソートして重複を除く。ブルートフォースとの一致をテストしている。
- `ComponentPool` は despawn 時に呼び出し側が `remove` する契約（世代が違えば `get` は None だが、値は残る）。
- 未着手: `cge-fnd`／`cge-bare`、Foundation の `/dev/input`・`FB_WAIT_VSYNC`・SGC スプライト・`/dev/vpu`、`tools/cge/`、エディタ、`cargo_src32.py` でのビルド確認と C 比の計測。

## フェーズ 0 と 640×480 対応（同日）

- 計測: `CLANG=... python examples/bench-cge/run.py --work <絶対パス>`。bench-c-rust の `run.py` を import して `HERE`／`KERNELS`／`reference`／`run_tool` を差し替えている。**`--work` は絶対パス**（testbench が別の cwd で動くため相対だと NotFound）。Windows では Clang は PATH にないので `CLANG="C:/Program Files/LLVM/bin/clang.exe"`（Clang 20、llvmlite 0.50 の LLVM 22 と違うが動いた）。
- `cge` は `alloc` を使うので、Rust のビルドに `--build-std core,alloc` と `#[global_allocator]` が要る（ベンチは何もしないダミーを置いた）。
- 結果は `doc/spec_CGE.md` §3.3.1。AABB 256×256 の総当たりは約 1.7M サイクルで 1 フレームの 2 倍 → グリッド必須。
- `cargo_src32.py` の `-o` のファイル名がそのまま WAX の image ID になる（`[a-z][a-z0-9_]*`）。`cge-smoke.wax` はハイフンで落ちる → `cge_smoke.wax`。クレート名も `cge_smoke`。
- 640×480: GP0 ビットマップは常に 320×240（VDP が 2 倍に拡大）。SGC と VPU だけ `RESOLUTION` で 640×480 の描画面を選べる。VPU の 640×480 ターゲットは色・Z で各 1.2 MB なので、RGB888 の領域（エンジンは使わない）に重ねて `0x130000`／`0x25C000` に置く（VRAM 4 MiB 内、`resolution.rs` のテストで確認）。`Mat4`／`Vec2`／`Aabb2` に `#[repr(C)]`（`Mat4` は transparent）を付けた（ベンチでバッファをキャストするため）。
- 未実装: `Resolution` を使うプラットフォーム層（`SGC_SET_RESOLUTION`、`VPU_SET_RESOLUTION` は仕様のみ）。
