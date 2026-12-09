# VPU v2 シェーダデモ（`examples/vpu-shader-demo-c`）

ベアメタル C のデモ。`python examples/vpu-shader-demo-c/build.py` で作り、`src32_testbench ... --dump-framebuffer x.ppm` で画を確かめた（VPU status 0）。

- **C 側で float 演算はできない**（llvm-src32 は浮動小数点命令を対象外にしている）。CPU は固定小数点で、`q(v, shift)` が binary32 のビット列を作る。`3.4` のような double リテラルも使わない（コンパイル時に畳まれる保証がない）。per-vertex／per-pixel の浮動小数点はシェーダに任せる。
- **VPU v2 の定数バンクはステージごとに 1 つで、同じステージのプログラム間で共有**される。`SET_SHADER` で切り替えても定数は残る・上書きされる。プログラムごとにレジスタ範囲を分けると、静的な定数は起動時の 1 回で済む。
- **vpuasm の制約**: 2 成分のスウィズル（`c21.zw`）は不可（1 か 4 成分）。dst のマスクは `.zw` でよい（`mov o0.zw, c21`）。`mad_sat o0.xyz, c3.y, r5.x, r4` のようにスカラ broadcast と `_sat` は使える。
- 32-bit の `int` で Q15 同士の積は 2^30 に収まるが、Q15 × 2.0（Q15 で 65536）や 3.4 × 1.05 は溢れる。toolchain の `int64` 乗算に頼らず、定数を手で畳むか `<<`／`>>` で書いた。
- Clang 22 と llvmlite 0.50（LLVM 20）の組み合わせでも -O1 のビルドは通った（CLAUDE.md の「LLVM メジャー版を合わせる」の警告は出なかった）。ただし保証はない。
- 描画先 2 枚（`0x400000`、`0x784000`）と Z（`0x52C000`）は重ならない。表示は `DISPLAY_BASE`（`0x8003001C`）に VSync 後に書く（`doc/spec_VPU.md` §5.3）。
