# /dev/vpu、/dev/sgc のダブルバッファ (src3453/src32#219)

- 面の番地はドライバが決める。`Low` の2枚目は `High` 用の確保領域の中（VPU `0x44B000`、SGC `0x6A3000`）なので 8 MiB で動く。`High` は VPU `0x784000`、SGC `0x8B0000` で、9 MiB／10 MiB 以上が必要。
- SGC の面を消すには、ドライバは `RESOLUTION` を往復させる（デバイスは解像度の変更で `SURFACE_BASE` と `DISPLAY_BASE` の面を消す）。この挙動を変えるなら `foundation/kernel/sgc.c` の `select_cleared` も直す。
- flip は BUSY が解けるまで IPC 層で待つ。新しい待ち操作を足すときは `ipc.c` の `vpu_wait` の条件と `ipc_pec_poll` の分岐の両方が要る（badge 6 が SGC）。
- エミュレータの VPU は FIFO 書き込み時に同期実行するので、`VPU_FLIP` の待ちはテストで通らない。SGC は VDP `tick` で実行するので待ちが起きる。
- RTL は `DISPLAY_BASE` 未対応で、有効化は UNSUPPORTED になる想定（未確認）。libsgc と Rust の `cge-fnd` にはラッパーがない。
