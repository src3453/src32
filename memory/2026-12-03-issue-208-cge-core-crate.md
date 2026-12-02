# CGE コア `sdk/rust/cge`（フェーズ 0〜2 の土台、Issue #208 の続き）

- `sdk/rust/cge` はハードウェアに触らない `no_std` クレート。`#![cfg_attr(not(test), no_std)]` でテストだけ std を使う（`f64` の正解値との比較のため）。実行: `cd sdk/rust/cge && cargo test`（ホストで動く。CPT32 向けのビルドとサイズ・速度の計測＝フェーズ 0 は未実施）。
- 内容: `Fx`（16.16）、`trig`（1024 分割の表＋線形補間、CORDIC の `atan2`）、`vec`、`mat`（行優先・列ベクトル、VPU と同じ）、`float`（`Fx`→binary32 を整数演算だけで）、`pack`（`CGP1`）、`entity`（世代付き）、`collide`（AABB・円・球・一様グリッド）。
- `src/tables.rs` は Python で生成した定数表（sin 1/4 周期 257 点、atan(2^-k) 16 点）。手で直さない。
- **sin/cos の誤差は約 2 LSB（< 3e-5）**。表の丸め 0.5 + 補間の `>>6` の切り捨て 1 + 線形補間誤差。最初 2e-5 で書いて落ちた。精度を上げるなら補間を丸めに変える。
- `float::fx_to_f32_bits` は全 `Fx` ではなく代表値＋乱数 20 万点を `as f32` とビット比較している。最近接偶数丸めと繰り上がり（仮数 24 bit 超 → 指数 +1）が肝。
- `Grid::pairs` は同じ組が複数セルに現れるので、ソートして重複を除く。ブルートフォースとの一致をテストしている。
- `ComponentPool` は despawn 時に呼び出し側が `remove` する契約（世代が違えば `get` は None だが、値は残る）。
- 未着手: `cge-fnd`／`cge-bare`、Foundation の `/dev/input`・`FB_WAIT_VSYNC`・SGC スプライト・`/dev/vpu`、`tools/cge/`、エディタ、`cargo_src32.py` でのビルド確認と C 比の計測。
