# デバッグ GUI の VPU／SGC／コンポジタ／CPU 統計ウィンドウ

- 表示は `src/debug_views.rs`、デバイス側の読み取りは `devices/sgc/sgc/debug.rs`、`devices/vpu/vpu/debug.rs`、`devices/debug.rs`。`prepare` が ImGui フレームの前にスナップショットと画像アップロードを行い、`draw_*` はそれだけを読む。
- コマンドログはウィンドウを開いている間だけ有効（閉じると `None`）。VPU はログ中だけ STATUS の COMMAND_ERROR／TARGET_ERROR を一時的に落として、そのコマンドが出したエラーか判定し、後で戻す。
- 画像は表示中のタブの分だけ作る（コンポジタの全画素サンプリングは重い）。タブは前フレームの表示から決まるので、切り替え直後の 1 フレームは `(no image)`。
- 画面の合成は `VdpFramebuffer::sample_sources` → `PixelSources::planes`。表示とデバッグプレビューが同じ経路を通る。ソースを足すときはここに足す。
- ImGui の出力は sRGB なので、デバッグ画像のテクスチャは `Rgba8UnormSrgb`。
- VPU の `CLEAR` は深度を常に 1.0 にする。深度ビューが全面黒でも不具合ではない。v1 の `DRAW_FLAT_TRIANGLE` は整数深度を書くので、深度ビューの値は v2 と同じ意味ではない。
- メニューバーの速度と MIPS は CPU エミュレーションに使ったホスト時間が基準（VSync 待ちを含まない）。`Performance` の Runtime と同じ定義。
- `cargo test --bin cpt32` は、ローカルの（gitignore された）`config.yaml` があると `memory_config_caps_vram_before_pcmram` と package 系 2 件が失敗することがある（2026-12-22 時点で変更前の HEAD でも同じ）。
- 見た目は、ウィンドウを開かずに wgpu のオフスクリーンテクスチャへ `draw_windows` を描いて PNG にすれば確認できる（一時テストで実施、コミットしていない）。
- 検証: `cargo test --lib -- debug vdp sgc vpu`、`cargo test --bin cpt32`。
