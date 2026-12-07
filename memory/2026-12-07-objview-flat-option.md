---
name: objview-flat-option
description: objview の -f（フラットシェーディングで開始）オプション
metadata:
  type: project
---

- `objview -f` は `DRAW_MODEL` の mode を FLAT(1) で始める。表示中の `g` で Gouraud(2) と切り替わるのは従来どおり。
- VPU の FLAT は幾何法線で頂点 0 を 1 回照明するので、`-s`（平滑化法線）の有無に関係なく面ごとの陰になる。
- 検証: `foundation/tests/objview` の `test_flat_shading_option`。この環境では testbench／Clang がなく skip（通過とは言えない）。
