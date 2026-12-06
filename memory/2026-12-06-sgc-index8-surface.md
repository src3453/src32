# SGC の INDEX8 描画面（SURFACE_FORMAT、libgui 高速化の第1段）

- `SURFACE_FORMAT`（SGC `0x34`、0=RGBA8888、1=INDEX8）を追加した（`src/devices/sgc/sgc.rs`、`doc/spec_SGC.md`「INDEX8 面」）。INDEX8 は 1 画素 1 byte の CLUT index（index 0 が透明、`SET_COLOR` は bit7:0）で、VRAM は RGBA の 1/4。640×480 でも既定 8 MiB に複数面が入る。形式を変えると現在の `SURFACE_BASE`／`DISPLAY_BASE` の面を 0 に戻す（`RESOLUTION` と同じ理由）。
- 実装: 描画関数を画素型でジェネリックにし（`[u8;4]` と `u8`）、`Paint` 列挙で `paint()` が形式ごとに振り分ける。表示は `render_frame` で index→CLUT（256 色）に変換。
- 動機: libgui／guisrv の窓描画を SGC FIFO へ任せ、窓バッファを VRAM に置いて DMAC で fb0 へ複写するため。**まだ未着手の前提**: ①窓は任意サイズだが SGC の面は `RESOLUTION` 固定の幅・stride（面サイズ／stride／クリップのレジスタが要る）、②FB_BLIT COPY は fb0 内のみで、VRAM 上の窓バッファからの複写がない、③`/dev/sgc`・libsgc に形式の操作がない（SET_COLOR も 6 bit 検査）、④RTL 未対応。
- 検証: `cargo test --lib devices::sgc`（`index8_surface_draws_indices_and_displays_through_the_clut`）。
