# objview の標準表示を PBR にした

`foundation/bin/objview.c`（共通部と `/dev/vpu` の表示）と `objview_pbr.c`（libgl の表示）。検証は `python -m unittest discover -s foundation/tests/objview`（`FND_MM=nommu` は下記の既存の失敗）。

- **MMU なしと FPGA のビルドは PBR を含めない**（`build.py` の `objview_pbr`、`-D OBJVIEW_NO_PBR`）。`build.py` の `extra=` は stb のコマンドの分岐が先に当たるので、定義は別の項として足す。
- nommu の 16 MiB では、この変更の前から objview は起動時に `out of memory` になり、テストは全件失敗する。
- PBR を始められない（`UNSUPPORTED`／`NO_MEMORY` で1枚も出ていない）ときは `/dev/vpu` の表示へ切り替える。確認は `build_program` を一時的に 0 にする。
- libobj 1.1 は `cpt_obj` の末尾に `pbr` を足した。`cpt_obj_material` は配列の要素なので大きさを変えない。
- 18000 三角形の PBR は testbench（`--cpu cached`、`gpu_timing: rtl`）で約 0.6 fps。CPU の頂点処理が詰まる。
- テクスチャは VPU ヒープ（8 MiB の VRAM で 384 KiB）に入るまで 256 から半分ずつ縮める。全ミップマップが入らないと libgl は level 0 だけを置いて「テクスチャなし」になるので、`glGetTexLevelParameteriv` の level 1 で判定する。
- 共通の照明は `foundation/bin/pbr_glsl.h`。objview のフラグメントシェーダは VSIv2 の上限 128 命令に近い。足すときは `glsl_host` で数える。
