# SGC / VPU のダブルバッファは DISPLAY_BASE (src3453/src32#218)

- 描画先（VPU は `SET_TARGET`、SGC は `SURFACE_BASE`）と表示元（`DISPLAY_BASE`、VPU `0x8003001C`、SGC `0x80010030`）は独立。reset 値は同じなので、レジスタを触らないプログラムは従来どおり。
- VPU の表示は `RESOLUTION` の大きさ・stride `width * 4` 固定。ターゲットの幅や stride は表示に影響しない。
- SGC の FIFO は VDP `tick` で実行され、その時点の `SURFACE_BASE` に描く。BUSY が解ける前に描画先を変えると、コマンドが別の面に出る。
- VBlank ラッチはない。VSync の直後に切り替える。
- 最低容量 8 MiB の空きは `0x784000` 以降の 496 KiB で、640×480 の裏面は入らない。
- Foundation の `/dev/vpu`、`/dev/sgc` と RTL は未対応。
