---
name: color-command-ansi
description: Foundation の color コマンドは ANSI 色番号 0–15 を SGR 30–37/90–97、40–47/100–107 で送る
metadata:
  type: project
---

`color [-b BG] [FG]`（`foundation/bin/color.c`）は 0〜15 の ANSI 色番号を基本 SGR で CONSOLE へ送る。引数なしは `ESC[0m`。

- 当初は生パレット（`38;5;n`）で実装したが、ユーザー指示で ANSI 色に変更し、console 側の対応は戻した。`38;5;n` は従来どおり読み飛ばされる（API §8.2）。
- シェルテスト・イメージのビルドは Clang がなく未実行。
