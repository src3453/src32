# libgl: OpenGL 1.1 on the VPU v2, and the /dev/vpu client heap (#234)

仕様は `doc/spec_Foundation_gl.md`（libgl）と `doc/spec_Foundation_API.md` §9.9（`/dev/vpu` のヒープ、`VPU_GET_INFO`／`VPU_HEAP_WRITE`／`VPU_SET_RECT`）。検証は `python3 -m unittest discover -s foundation/tests/gl`（`FND_MM=nommu` でも）と `foundation/tests/vpu`、`foundation/tests/objview`。

- **/dev/vpu の v2 はヒープの offset で番地を書く**。ドライバ（`kernel/vpu.c` の `relocate`）が `SET_TEXTURE` と `DRAW_V2` を検査してヒープの基底を足す。`DRAW_V2` の頂点範囲の検査には、ドライバが投入した最後の有効な `SET_ATTR_LAYOUT` の stride が要る（`layout_stride`。open／`VPU_RESET`／close で 0 に戻り、その間の `DRAW_V2` は BAD_ARG）。stride は投入が確定したときだけ更新する（FIFO が満ちて入らなかったコマンドで変えない）。
- ヒープは VRAM 8 MiB では `0x180000`〜`0x1FFFFF`（どの VDP モードでも空き）、`0xB00000` 以上なら `0xA00000` から上全体。`spec_CGE.md` §10.1 の表に載せた。
- **`VPU_HEAP_WRITE` は FIFO と順序がない**。libgl は頂点リングが一周するときとテクスチャを書く前に、必ずバッチを描いて `VPU_WAIT_IDLE` する。忘れると描画待ちのコマンドが新しい内容を読む。
- **VPU のクリップは描画ターゲット全体の縁**なので、glViewport を行列だけで実装すると図形がビューポートの外へはみ出す。`VPU_SET_RECT`（ドライバが部分矩形の `SET_TARGET` を入れる。クライアントは `SET_TARGET` を送れない）で描画矩形＝ビューポート∩画面（∩シザー）にし、行列はその矩形の中への拡大・移動にした。`VPU_SET_RECT` はカーネルが直接 FIFO へ入れるので、**呼ぶ前に溜めたコマンドを submit する**（libgl の `fgl_send_rect`）。`glClear` はシザーの箱か画面全体の矩形で消す。
- VPU の `CLEAR` も `SET_STATE` 7 の精度に従い、RGB555（reset 値）ではディザが掛かる。最初の描画より前の `glClear` で状態 7 を送っていなかったため背景が 58/66 の縞になった。CLEAR の前にも精度を送る。
- **WAL ABI は float／double を渡せない**。float を取る GL 関数は `<GL/gl.h>` の `static inline` にし、bit 列を `fgl_*` の export へ渡す。export 一覧 `lib/gl/gl.exports` はヘッダの非 inline 宣言と一致させる（追加したら両方）。
- Foundation の C は Extension F の FPU で float を普通に使える（libm はないので `sinf`/`cosf` は自前、`__builtin_sqrtf` は使える）。古い記録の「float を使えない」は当てはまらない。
- VPU の透明な画素はその下のコンソールを見せる。libgl は alpha を常に 255 に保つ（clear は alpha 255、`SET_STATE` 6 の alpha は常にマスク、ブレンドの alpha 式は dst を保つ）。
- 640×480 のダブルバッファは VRAM 9 MiB 以上が要る（`back_color[1]` = `0x784000`）。8 MiB では `VPU_SET_DOUBLE_BUFFER` が NO_MEDIA なので、libgl はシングルバッファへ落とす。テストの config は `vram_mib: 8`。
- エミュレータは背面カリング（状態 2）に対応している。平行光源だけの立方体は面ごとに 1 色なので、画素の色数を数えるテストは 3 色で正しい（ディザがあると色数が増えて見逃す）。
