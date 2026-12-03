---
name: cge-phase4c-tilemap
description: CGE タイルマップ（TILESET/TILEMAP の形式、変換、エディタ、cge::tilemap）と未実装の範囲
metadata:
  type: project
---

# CGE フェーズ 4c: タイルマップ（Issue #208 の続き、[[cge-phase4b-editor]] の次）

- 実装: `src/cge/tilemap.rs`（YAML と `TILEMAP` の書き出し）、`src/cge/convert.rs` の `tileset`、`src/cge/project.rs`（`kind: tileset`、`maps:`、`attrs`）、`src/cge/editor.rs`（`MapDoc`、`paint`、`flood_fill`、`resize_map`、`add_map`、`tileset_preview`）、`src/cge_editor_ui.rs` の `map_view`、ゲストの `sdk/rust/cge/src/tilemap.rs`。形式の正は `doc/spec_CGE.md` §11.2。
- **属性はセルごとではなくタイルごと**で、`cge.yaml` の `attrs`（タイル番号 → 名前）から `TILEMAP` の末尾に入る。範囲外のタイル番号や未知の属性名は、そのアセット名つきのビルドエラー。
- INDEX8 は「PNG のパレット番号 + 64」を格納する（先頭 64 色はスプライトと文字、[[cge-phase2-sprites]]）。192 以上の番号はエラー。RGB555 は alpha を無視する（BG は不透明）。
- ホストとゲストで形式を別々に持つ点は [[cge-phase4a-asset-pipeline]] と同じ。ゲスト側のテストの定数（`SET`、`MAP`）は、ホストのテストの出力を写した golden なので、形式を変えたら両方を直す。ゲストは属性の 4 byte 境界の padding を要求しない。
- エディタの undo は `map_mode` で対象が切り替わる（`Some(i)` ならマップ i）。ペイントの 1 ストロークは `edit_map` の key "paint" で 1 回にまとまり、`end_edit_group`（マウスを離したとき）で区切る。塗りつぶしと resize は毎回別の undo。
- **未実装**: BG をビットマップへ貼る実行時の描画（DMAC の BitBlt）、スクロール、衝突判定への適用、シーンとマップの結びつけ（今は名前でゲームが読む）、`.tmx` の取り込み、属性の編集 UI（`cge.yaml` を直接編集）。画面は前回同様に目視確認できていない（起動して panic しないことだけ確認）。
- 見本: `examples/cge-sample/maps/level1.yaml`（20×15、地面と棘）、`assets/tiles.png`（4 タイル）。
- 検証: `cargo test --lib cge::`、`cd sdk/rust/cge && cargo test`、`cargo run --bin cge-tool -- build examples/cge-sample`。
