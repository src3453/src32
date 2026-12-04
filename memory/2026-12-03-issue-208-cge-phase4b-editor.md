---
name: cge-phase4b-editor
description: CGE エディタ（cge_editor）の構成と、imgui の描画リスト・画面確認の落とし穴
metadata:
  type: project
---

# CGE フェーズ 4b: `cge_editor`（Issue #208 の続き、[[cge-phase4a-asset-pipeline]] の次）

- 構成: 状態と操作は `src/cge/editor.rs`（`Editor`。GUI なしでテストできる）、画面は `src/cge_editor_ui.rs`、窓と GPU の土台は `src/bin/cge_editor.rs`（`music_editor` の複製）。見本は `examples/cge-sample`（`cge-tool build` も通る）。
- **`src/bin/` に `.rs` を足すと自動で別バイナリになる**。UI のモジュールは `src/` に置き、`#[path = "../cge_editor_ui.rs"]` で読む（`music_editor` の `audio.rs` と同じ）。
- **imgui 0.12 は窓の `DrawListMut` を同時に 1 つしか持てない**。ヘルパー関数の中で `ui.get_window_draw_list()` を呼ぶと、呼び出し側が持っていれば panic する。`&DrawListMut` を引数で渡す。
- アンドゥの粒度: `Editor::edit` は 1 操作 1 回、`edit_grouped(key)` は同じ key が続く間 1 回（ドラッグ、インスペクタの入力）。`end_edit_group` で区切る（マウスを離す、入力が非アクティブになる）。
- **画面の見た目は確認していない**。この環境では素のバイナリを `screencapture` できず（"could not create image from display"）、computer-use も .app でないと許可できない。起動して数秒 panic しないことと、`editor.rs` のホストテストだけが根拠。次に触る人は目視で確認する。
- 未実装: タイルマップ、3D プレビュー、ゲームのビルドと実行、ホットリロード、アセット追加 UI、ゲストがシーンから spawn する経路。
- 検証: `cargo test --lib cge::`、`cargo build --bin cge_editor`、`cargo run --bin cge_editor -- examples/cge-sample`。
