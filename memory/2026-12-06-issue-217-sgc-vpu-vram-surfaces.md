# SGC / VPU の描画面は VRAM 上にある (src3453/src32#217)

- VPU の色・Z は `SET_TARGET` の番地に直接描く。VDP が合成するのは現在の色ターゲットそのもので、内部の面はもうない。描画先と表示元は分けられない（ダブルバッファが要るなら表示番地レジスタを足す）。
- SGC のコマンド描画面は `SURFACE_BASE`（`0x8001002C`）。スプライトはフレーム取得時に合成するだけで VRAM には書かない。
- 既定の番地は VPU 色 `0x400000`、Z `0x52C000`、SGC `0x658000`。このため VRAM の最低・既定容量は 8 MiB。先頭 4 MiB の既存の割り当て（PCG、ビットマップ、スプライトのプール）は変えていない。
- 以前の Foundation の VPU High ターゲット `0x130000` は INDEX8 640×480（`/dev/fb0` 形式 3）と同じ番地で、VPU が実際に描くと壊し合う配置だった。VRAM に面を足すときは [spec_CGE §10.1](../doc/spec_CGE.md) の表を確かめる。
- SOFT_RESET は「既定ターゲットに戻して、既定の面だけ初期化」。独自ターゲットの VRAM は残る。
- `DRAW_FLAT_TRIANGLE` の整数深度は Z 語を符号付き整数として比較する（CLEAR の 1.0 = 1065353216 より小さければ通る）。`CLEAR` の depth 引数は今も無視する（`vpu_tnl_triangle.sol`、`vpu_terrain_flight.sol` が 0 を渡しているので、仕様どおりにするなら先に直す）。
- RTL（src32-sv）は変更していない。VRAM 8 MiB と VRAM 上の面への対応は未着手。
