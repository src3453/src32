---
name: cge-phase4a-asset-pipeline
description: CGE フェーズ 4a（アセットパイプライン、cge-tool、cge::scene）の設計判断と落とし穴
metadata:
  type: project
---

# CGE フェーズ 4a: アセットパイプラインと `cge-tool`（Issue #208 の続き）

- 実装: `src/cge/{png,pack,convert,scene,project}.rs`（`cpt32::cge`）、`src/bin/cge_tool.rs`、ゲスト側は `sdk/rust/cge/src/scene.rs` と `pack.rs` の `KIND_*`。形式の正は `doc/spec_CGE.md` §11.2 と各ファイル冒頭のコメント。
- **`tools/cge/`（Python）にしなかった理由**: この環境の Python に PIL も yaml もなく、PNG のデコードと YAML の読み書きが標準ライブラリだけでは重い。`yaml_serde` と `miniz_oxide`（`zip` 経由で Cargo.lock に既にある）を使えるホスト Rust にした。エディタ（フェーズ 4b）と同じライブラリを共有できる利点もある。仕様 §4.1 は直してある。
- PNG デコーダは **CRC を検証しない**（取り込み用）。非インターレースのみ。テストのエンコーダも CRC は 0 で、外部ツールに渡す PNG は作れない。
- SPR の色: インデックス PNG は番号そのまま（8 以上はエラー）、RGBA は `palette` の `group` の 1〜7 番への最近傍。0 は常に透明。パレットは 8 色 × 8 組で、シーンの `palette` は 0〜7 の組番号を `*8` した base でレコードに入る。
- MODEL は 36 三角形まで（`MODEL_UPLOAD` 1 コマンドが IPC 1 回 = 1024 語に収まる制約。[[cge-phase3-3d]] 参照）。変換で拒否する。
- **ホストの `scene.rs` とゲストの `cge::scene` は別クレートで、バイト列の一致は手で書いた golden（`sdk/rust/cge/src/scene.rs` の `GOLDEN`）と `record_layout` テストの二重管理**。レコードの書式を変えたら両方を直す。
- 検証: `cargo test --lib cge::`、`cd sdk/rust/cge && cargo test`、`cargo run --bin cge-tool -- build <dir>`。
- 未着手（フェーズ 4b）: `cge_editor` の GUI、TILESET／TILEMAP／SFX、glTF／`.tmx`／WAV、ゲストの `cge` がシーンからエンティティを生成する経路（`Scene` を読むだけで、spawn はしていない）、ホットリロード。見本を「エディタだけで作り直す」という完了条件は未達。
