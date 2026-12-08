# VPU v2 の WGSL リコンパイラ（近似・JIT）

`doc/plan_VPU_wgsl_recompiler.md` を実装した記録。契約は `doc/spec_VPU.md` §11、ビット一致の正は従来どおり `fmath.rs`／`shader.rs`／`pipeline.rs`／`texture.rs` と FPGA。

- **構成**: `src/devices/vpu/wgsl.rs` だけ。`Program` から VS モジュールとラスタライザ+FS モジュールの WGSL を直接生成する（中間 IR なし）。`DRAW_V2` 時に生成し、ソースの FNV-1a ハッシュで `ComputePipeline` をキャッシュする。GPU デバイスは `LazyLock<Mutex<Slot>>` でプロセスに 1 つ。キャッシュミスで実際にコンパイルしたときだけ `tracing::info!`（stage・命令数・精度・サンプラ数・アダプタ・backend・hash）を出す。キャッシュヒットでは出さない。
- **有効化**: 既定は CPU。`config.yaml` の `vpu.gpu: true` を GUI と `src32_testbench` が起動時に適用する（`Vdp::set_vpu_gpu`）。キーが無ければ `CPT32_VPU_GPU=1` が既定。直接 API は `Vpu::set_gpu(true)`。アダプタ無し・検証エラー・readback 失敗は CPU 経路へフォールバックする。フォールバックは VRAM を書く前（readback 成功後にだけ書く）なのでコマンドの意味は変わらない。
- **パイプライン**: attributes を CPU で `vec4×16` にデコード → VS compute → クリップ頂点を readback → `pipeline::clip` を CPU で共有 → ラスタ+FS compute → カラー/深度を readback。ビューポート、スナップ、top-left、透視補正、Z、ブレンド、RGB555 は WGSL 側。ハードウェアラスタは使わない。
- **ラスタの向き**: 画面座標の `area > 0` は背面（カリング対象）で、そのとき頂点順はそのまま。`area < 0` のとき `[0,2,1]` に入れ替える。CPU の `Coverage::new` と同じ規則。逆にすると全画素が欠ける。
- **WGSL の落とし穴**: `array<vec4<f32>, 8>` に対する `vary[k][j]` のような「配列→ベクタの 2 段動的添字への store」は naga が不正な store 型として拒否する（実測: `InvalidStoreTypes`、または `Index 4 is out of bounds`）。varying は使う場所で `tris[base + vertex*9 + 1 + k]` を直接読む。
- **検証の高速化**: wgpu のエラーは「Entry point main at Compute is invalid」としか出ない。`naga`（dev-dependency、wgpu と同版 29）で生成 WGSL をパース・validate するテストを置くと、GPU 無しで即座に原因が分かる。全オペコード + TEX/TXB/TXL + KIL + FP16 を 1 つの FS で検証している。
- **エラー スコープ**: wgpu 29 は `device.push_error_scope(...)` が `ErrorScopeGuard` を返し、`guard.pop()` が future。スコープはスレッド局所なので push/pop は同じスレッド（同じ `draw` 呼び出し）で行う。検証エラー時はそのプロセスで GPU 経路を無効化する。
- **wgpu 29 の API**: `PipelineLayoutDescriptor` は `bind_group_layouts: &[Option<&BindGroupLayout>]` と `immediate_size`。`device.poll(PollType::wait_indefinitely())`。
- **近似の範囲**: RCP/RSQ/EX2/LG2 は組み込み関数、FTZ と FP16 丸めは整数ビットで実装。テクスチャはレベル 0・2D のみ（キューブは面 0、LOD/自動ミップ無し）、ラップとバイリニアは自前。
- **テスト**: `cargo test --lib vpu`。`generated_wgsl_validates` は GPU 不要。`gpu_path_draws_the_v2_scene` と `gpu_path_samples_textures` は CPU と比較（色 ±1、深度一致）し、アダプタが無ければ skip（skip を通過報告しない）。
