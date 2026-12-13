# libgl の GLSL で PBR を描く（pbrdemo）

`foundation/bin/pbrdemo.c`。検証は `python3 -m unittest discover -s foundation/tests/gl`（`-k pbr`）。

- **GGX＋Smith 近似＋Schlick＋解析環境光は VSIv2 の 128 命令に収まる**（球 104、法線・ORM テクスチャ付き 123）。テクスチャ版は残り 5 命令で、光源をもう1つ足すのは入らない。VSIv1（64 命令、FPGA）には収まらず、リンクエラーになる。
- 命令数はホストで確かめられる。`foundation/tests/gl/glsl_host.c` を `lib/gl/glsl*.c` とビルドし、`glsl_host VS FS` の `code 1 <isa> <命令数>` を読む（Windows では `clang -D_CRT_SECURE_NO_WARNINGS`）。
- **速度は頂点側の CPU が先に詰まる**。testbench（`--cpu cached`、320×240）で、`gpu_timing` なし／`rtl` の順に、球15個（添字 21600）は 3.0／2.2 fps、トーラス（添字 6912）は 5.3／3.5 fps、球の 640×480 は 3.0／1.5 fps。libgl は `glDrawElements` を CPU で展開するので、頂点を減らすか `DRAW_V2` のインデックス描画（仕様 §6 の 2）が効く。
- 出力は線形色を Reinhard＋ガンマ 2（`sqrt`）にしたので、金は淡くなる。テクスチャの albedo も平方根で持ち、シェーダで2乗する（sRGB テクスチャはない）。
- cube map も `texture2DLod` もないので、環境は反射ベクトルの y だけで作る空と地面の式。映り込みの画像を使うなら、粗さごとの段を手で選ぶ別の方法が要る。
- nommu では libgl のリンクに約 960 KiB の連続ヒープが要る。`pbrdemo` は `heap_hint` を 1.25 MiB にし、メッシュとテクスチャ作業領域はリンクの後にヒープから取る（静的に持つと起動やリンクが `out of memory` になる）。シェーダのログは `fndglTerminate` の画面切り替えで消えるので、終了後に表示する。
