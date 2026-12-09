# VPU v2 シェーダー → WGSL リコンパイラ

状態: 実装済み（近似・高速パス）。契約の正は [spec_VPU.md](spec_VPU.md) §11 で、この文書はその実装方針と現在の実装をまとめる。

## 1. 目的と方針

VPU v2 のシェーダー（§11.3、128-bit 固定長命令）を WGSL へ変換し、GPU（wgpu）で実行する。

- 命令列は分岐もループもない直線コードで、`SHADER_UPLOAD` の静的検証を通ったものだけが来る。変換は機械的である。
- **ビット一致の基準は、これまでどおり `shader.rs` のソフト実装（と FPGA）に置く。** GPU 版は ULP 差を許す近似パスで、既定では無効。CPU の参照経路はそのまま残る。
- VS・ラスタライザ・FS のすべてを WGSL の compute shader で実行する。ハードウェアのラスタライザ、深度、ブレンド、サンプラは使わない。

## 2. 実装

実装は `src/devices/vpu/wgsl.rs` に閉じている。デコードと静的検証は `shader.rs` を共有し、重複実装しない。追加の IR は持たず、`Program` から WGSL の文字列を直接生成する。

### 2.1 Just-In-Time コンパイル

- `DRAW_V2` のたびに `(VS, FS)` の WGSL を生成し、そのソース文字列の FNV-1a ハッシュをキーに `wgpu::ComputePipeline` をキャッシュする（`vs_cache`、`raster_cache`）。同じプログラムの 2 回目以降はパイプラインを作らない。
- 生成するのは VS モジュール（1 頂点 = 1 invocation）とラスタライザ + FS モジュール（1 画素 = 1 invocation）の 2 つ。
- 新しくパイプラインをコンパイルしたときは `tracing::info!` を 1 行出す（stage、命令数、精度、サンプラ数、アダプタ、バックエンド、WGSL のハッシュ）。キャッシュに当たった描画では出さない。
- GPU デバイスはプロセスで 1 つ（`LazyLock<Mutex<Slot>>`）。アダプタが無い環境では失敗を記憶し、以降は即座に CPU 経路へ落ちる。

### 2.2 1 回の描画

```
attributes (CPU で vec4×16 にデコード)
  → [VS compute] → クリップ頂点を readback
  → CPU で §11.7 のクリップ（参照実装と共有）
  → [ラスタライザ + FS compute] → カラー/深度を readback → VRAM
```

- クリップは `pipeline::clip` をそのまま使う（固定機能で、三角形数が変わるため）。ビューポート、1/16 画素スナップ、top-left rule、透視補正、Z、ブレンド、RGB555 は WGSL 側で §11.7–11.9 に沿って実装する。
- ラスタライザは画素ごとに全三角形を順に見る単純な構造（描画ごとに 1 dispatch）。三角形ごとの dispatch を避け、深度とブレンドの順序を保つ。
- GPU の結果はカラーバッファ（RGBA8）と深度バッファ（binary32）から readback し、ターゲットのストライドに従って VRAM へ書く。VRAM は readback が成功するまで変更しないため、途中で失敗したら CPU 経路で描き直せる。

### 2.3 レジスタの写像

| VPU | WGSL |
|---|---|
| `r0`〜`r15` | 関数ローカルの `var rN: vec4<f32>` |
| `o` | ローカル変数。VS は 9 vec4 を結果バッファへ、FS は `FsOut` を返す |
| `c0`〜`c255` | `var<storage, read>` の `array<vec4<f32>, 256>` |
| `v`（VS） | `SET_ATTR_LAYOUT` に従って CPU でデコードした `array<vec4<f32>>` |
| `v`（FS） | `run_fs(v0..v8)` の引数（補間済み varying） |

一時・出力レジスタは開始時に 0 で初期化する（§11.2）。`SHADER_UPLOAD` の検証が `o0` の全成分書き込みを保証するので、VS は全 `o` を、FS は `o0` を必ず結果へ詰める。

### 2.4 オペランドと結果

- swizzle は `vec4<f32>(v1.z, v1.y, v1.x, v1.w)` のように展開する。恒等はそのまま。
- ソースは「FTZ →（FP16 なら丸め）→ `abs` → `negate`」の順。テンポラリの読み出しは FP16 丸めをしない（参照実装と同じ）。
- write mask は全成分なら `rN = wr4(x)`、一部なら `rN.x = wr(x.x)` と成分ごとに書く。
- `saturate` は NaN を 0 にしてから `[0,1]` へクランプする。
- `MIN`/`MAX`/`SLT`/`SGE`/`CMP` は `select` で参照実装の NaN 規則（比較偽は 2 番目のオペランド）を書く。
- `KIL` は FS のローカル `killed` フラグを立て、ラスタライザがその画素の書き込みを省く（compute に `discard` は無い）。
- `TEX`/`TXB`/`TXL` は使用ユニットごとの `texture_2d<f32>` バインディングを生成し、`textureLoad` で自前サンプリングする。

### 2.5 数値（近似）

- FTZ/DAZ は整数ビットで実装（`bitcast<u32>` の指数 0 判定）。FP16 モードも `f16` 型ではなく仮数 10 bit への丸めとして実装する。
- `RCP`/`RSQ`/`EX2`/`LG2` は WGSL の `1.0/x`、`1.0/sqrt(abs(x))`、`exp2`、`log2` を使う。§11.4 の整数表は使わない。
- `MAD` とドット積は式の順序を保つが、バックエンドの FMA 融合は許容する（差は ULP 単位）。
- ブレンド、深度テスト、RGB555 + Bayer、書き込みマスクは 8-bit 整数 / 整数演算で参照実装と同じ式を書く。

### 2.6 テクスチャ

- レベル 0 のみ、2D のみ。キューブマップは面 0 を使う。
- ラップ（REPEAT/CLAMP/MIRROR）と拡大/縮小バイリニアのビットは WGSL 内で処理する。LOD と自動ミップは無い。
- テクスチャは描画時に `Texture::rgba8` で VRAM から RGBA8 へ展開し、`Rgba8Unorm` としてアップロードする（VRAM の内容が次の描画から見える契約は保つ）。

## 3. 有効化とフォールバック

- `config.yaml` の `vpu.gpu: true` で有効になる（GUI と `src32_testbench` が起動時に適用）。`vpu.gpu` が無いときは環境変数 `CPT32_VPU_GPU=1` が既定になる。直接 API は `Vpu::set_gpu(true)`。既定は無効。
- アダプタが無い、シェーダの検証に失敗する、readback に失敗する、のいずれかでは `draw_v2` が参照経路へフォールバックする。検証エラーは `tracing::warn!` を出し、そのプロセスでは GPU 経路を無効化する。
- フォールバック時点で VRAM は変更されていないので、コマンドの意味は変わらない。

## 4. 既知の制限

- 画素ごとに全三角形を走査するため、三角形数が多い描画は遅い。描画ごとにターゲット全体をアップロード/readback する。
- キューブマップ、ミップ、LOD、`TXB` のバイアスは近似（無視または面 0）。
- ハードウェアラスタライザは使わない（段階 2 は未実装）。
- バックエンドごとの FMA 融合・denormal の実測は未実施。

## 5. 検証

- `cargo test --lib vpu`。
- `devices::vpu::wgsl::tests::generated_wgsl_validates` が naga で全オペコード・テクスチャ・FP16 の生成 WGSL を検証する（GPU 不要）。
- `gpu_path_draws_the_v2_scene` と `gpu_path_samples_textures` は CPU 参照実装との比較（色は ±1、深度は一致）。アダプタが無い環境では skip し、skip を通過として報告しない。
- 表やシェーダー仕様を変えたら `python tools/vpu/gen_tables.py`（CPU 参照側）。

## 6. 未決事項

- 速度優先で wgpu の render pipeline（ハードウェアラスタ・Z・ブレンド）に載せる段階 2 を持つか。
- 三角形数が多い描画向けに、三角形ごとの dispatch かタイル分割を入れるか。
- 表引き 4 命令を WGSL の定数配列でビット一致にするか（現状は組み込み関数による近似）。
- 対象バックエンド（Vulkan / Metal / DX12）ごとの FMA 融合と denormal の実測。
