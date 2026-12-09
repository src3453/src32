---
name: vpu-v2-1-lowprec-proposal
description: VPU v2.1 の低精度演算の草案（doc/spec_VPU_v2_1_lowprec_proposal.md）の方針と、決めたこと・未測定のこと
metadata:
  type: project
---

`doc/spec_VPU_v2_1_lowprec_proposal.md` に Draft を書いた。採用したら `doc/spec_VPU.md` §11 へ取り込んで削除する。RGB888 の草案（[[vpu-v2-1-rgb888-proposal]]）とは独立に採用でき、CAPS のビットだけ共有する（bit6 が RGB888、bit7〜9 が低精度）。

- **目的は FPGA のスループットとコスト**（ユーザーが選んだ）。契約は v2 と同じくビット一致で、低精度でも丸めと flush を規則で固定する。
- 現行の FP16 モード（FS のみ、プログラム単位）は「値の丸め規則」で、レジスタも ALU も binary32 のまま。ハードウェアを軽くはしない。それが出発点。
- 3 案: A 命令単位の H フラグ（W0 の予約ビット `[4]`、VS の FP16 も許す）、B 8-bit 固定小数点の色演算（RGBA8 語、`mul8` はブレンドの定義と同じ、`TEX8` は除算前の整数を返す）、C packed FP16（1 語に half 2 つ）。採用は A → B → C の順を推奨し、C は FPGA の実測後に決める。
- **未測定**: FPGA の面積・DSP・クロックへの効果は数値を持っていない。文書は「目安」「未測定」と書いた。合成結果が出たら見直す。
- 未決の主なもの: FP16 の subnormal を現行の FTZ（`2^-14` 未満を 0）のままにするか、IEEE binary16 へ寄せるか。FTZ は FPGA の面積で有利。
