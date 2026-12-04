# Foundation キーボードレイアウト（en_US / ja_JP）

- console サービス（`foundation/services/console/con_pcg.c`）が PeC の HID usage を文字へ変換する表を持つ。レイアウトは `CON_SET_LAYOUT`/`CON_GET_LAYOUT`（0x100B/0x100C、`FND_KBD_EN_US`/`FND_KBD_JA_JP`）で選び、シェルの `keymap [en_US|ja_JP]` が使う。既定は en_US、永続化なし。
- **変換は押下時**（`decode`）。切替前に待ち行列へ入ったキーは変わらない。テストで切替直後に入力すると旧レイアウトで変換されるので、`screen(step=40)` のようにバッチ間隔を空ける（既定の6フレームだと `keymap ja_JP` の実行中に次の行が届く）。
- JIS の `]` は USB では usage 50 だが、GUI（winit の `Backslash`→0x31）では usage 49 で届く。ja_JP は両方を `]` にする。ろ（135）と￥（137）は ja_JP だけ `\` を返す。
- `ja_JP` では `_` が Shift+ろ なので、US 配列前提のテストベンチ（`--type`）からは `keymap en_US` を打てない。テストは ja_JP で終える。
- ツールチェーンメモ：このセッションの Bash では C のバックslashを含む文字列が崩れやすい。ソース編集は Edit ツールで行うこと。
- 検証：`python -m unittest discover -s foundation/tests/shell -k keymap`（全体33件も通過）。
- 未対応（今後）：レイアウトの永続化（`/etc` 等）、AltGr・dead key、ja_JP の入力メソッド（かな入力）、UART 入力への適用、en_GB など他言語。
