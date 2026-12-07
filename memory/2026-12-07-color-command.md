---
name: color-command-raw-palette-sgr
description: Foundation の color コマンドと console の SGR 38;5;n／48;5;n（生パレットインデックス）の契約
metadata:
  type: project
---

`color [-b BG] [FG]`（`foundation/bin/color.c`）は CONSOLE へ `ESC[38;5;FG;48;5;BG m` を送る。引数なしは `ESC[0m`。

- console（`services/console/con_pcg.c`）は `38;5;n`／`48;5;n` を **生の PCG パレットインデックス**として扱う。`fg`/`bg` は ANSI 0–15 か `RAW_COLOR | n`。基本16色の `colors[]` 表と bold の高輝度化は通らない。n>255 は無視、`38;2;r;g;b` は従来どおり読み飛ばす。
- UART 側（`con_uart`）はこの SGR を解釈しない。
- ホストテスト `foundation/tests/console/host.c` に追加。以前の「`48;5;0` は bg==0 のまま」という前提は、生インデックスになったので変えた。
- この環境（clang なし）ではシェルテスト・イメージのビルドを実行していない。`/bin/color.wax` の実機動作は未確認。

**How to apply:** 色まわりの SGR を変えるときは `colors[]` 経由か生かを区別する。
