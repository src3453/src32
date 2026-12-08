---
name: vpu-v2-1-rgb888-proposal
description: VPU v2.1 の RGB888 出力の草案（doc/spec_VPU_v2_1_proposal.md）を書いた経緯と、現行の量子化がどこにあるか
metadata:
  type: project
---

`doc/spec_VPU_v2_1_proposal.md` に Draft を書いた。採用したら `doc/spec_VPU.md` へ取り込んで削除する（v2 の提案と同じ扱い、[[2026-12-09-vpu-v2-proposal]]）。

- **メモリ形式は元から RGBA8888**。RGB555 は「書き込み時に 5 bit へ量子化して 8 bit へ展開する」だけで、場所は `vpu.rs` の `Target::write_pixel` と `pipeline.rs` の出力段（`rgb555_dither`）、WGSL 側は `wgsl.rs` の `rgb555`。VDP は `DISPLAY_BASE` の面をそのまま読み、再量子化しない。したがって RGB888 は「量子化を切るモード」で足り、新しい画素形式は不要。
- 設定は `SET_STATE` の状態 ID 7（0=RGB555 既定、1=RGB888）、`CAPS` bit6。`SET_TARGET` に 7 語目を足す案は、payload 長 6 語固定の v1 と非互換になるので採らなかった。
- 動機はポストプロセス（中間ターゲットを読む多パスで、パスごとの 5 bit 化と Bayer 模様が累積する）。**Why:** 設計相談で、レンダーターゲットのテクスチャ化は既にできるが量子化が障害になると分かったため。
- **How to apply:** 実装するときは `CLEAR`（`write_pixel` を通る）とブレンドの dst の注記（「RGB555 展開済み」）も一緒に直す。
