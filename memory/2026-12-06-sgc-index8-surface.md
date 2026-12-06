# SGC の INDEX8 描画面（SURFACE_FORMAT、libgui 高速化の第1段）

- `SURFACE_FORMAT`（SGC `0x34`、0=RGBA8888、1=INDEX8）を追加した（`src/devices/sgc/sgc.rs`、`doc/spec_SGC.md`「INDEX8 面」）。INDEX8 は 1 画素 1 byte の CLUT index（index 0 が透明、`SET_COLOR` は bit7:0）で、VRAM は RGBA の 1/4。640×480 でも既定 8 MiB に複数面が入る。形式を変えると現在の `SURFACE_BASE`／`DISPLAY_BASE` の面を 0 に戻す（`RESOLUTION` と同じ理由）。
- 実装: 描画関数を画素型でジェネリックにし（`[u8;4]` と `u8`）、`Paint` 列挙で `paint()` が形式ごとに振り分ける。表示は `render_frame` で index→CLUT（256 色）に変換。
- 動機: libgui／guisrv の窓描画を SGC FIFO へ任せ、窓バッファを VRAM に置いて DMAC で fb0 へ複写するため。**まだ未着手の前提**: ①窓は任意サイズだが SGC の面は `RESOLUTION` 固定の幅・stride（面サイズ／stride／クリップのレジスタが要る）、②FB_BLIT COPY は fb0 内のみで、VRAM 上の窓バッファからの複写がない、③`/dev/sgc`・libsgc に形式の操作がない（SET_COLOR も 6 bit 検査）、④RTL 未対応。
- 検証: `cargo test --lib devices::sgc`（`index8_surface_draws_indices_and_displays_through_the_clut`）。

## 第2段: 面の大きさ・クリップ、/dev/sgc の操作

- SGC レジスタ `SURFACE_WIDTH/HEIGHT/STRIDE`（0x38/0x3C/0x40、0=既定）と `CLIP_MIN/MAX`（0x44/0x48）。描画面（`SURFACE_BASE`）だけの形で、表示面は常に `RESOLUTION` 大。描画関数は `Clip{stride,x0,y0,x1,y1}` を受ける。`SCREEN_FILL` はクリップ内だけを塗る。stride<幅は INVALID_CONFIG で画素を捨てる。
- カーネル: `SGC_SET_FORMAT`(0x120A)、`SGC_SET_TARGET`(0x120B、INDEX8 のみ、窓プール `0x240000〜0x3FFFFF`)、`SGC_SET_CLIP`(0x120C)。どれも BUSY（FIFO に語が残る）のときは BUSY。`SET_TARGET` に `0xFFFFFFFF` を渡すと既定の面**とクリップ**へ戻る（クリップを戻し忘れて、既定の面に描いた矩形が全部クリップされる事故があった）。
- 検証: `cargo test --lib devices::sgc`、`python -m unittest discover -s foundation/tests/sgc`（`FND_MM=nommu` も）。ゲストの `sgccheck i`（表示）と `ic`（引数検査だけ、終了する）。
- **未解決の懸念（guisrv を SGC へ移す前に決める）**: SGC の FIFO は VDP tick（フレームに 1 回）に最大 256 語を消費する。GLYPH は 4 語なので 1 フレームに約 60 文字、RECT は 5 語。窓ごとに描画先を切り替えるには BUSY が解けるのを待つので、窓 1 枚につき 1 フレームかかる。端末窓（64×20 字）の再描画は 20 フレーム以上になり、CPU のソフト描画より遅い可能性が高い。FIFO を 1 tick で消費する語数の増加（またはコマンドごとに即時実行）が前提になる。
- まだ: `FB_BLIT` の COPY は fb0 内のみ（窓プールからの複写がない）、libsgc の 8 ビット色、guisrv の移行、RTL。

## 第3段: FIFO を即時実行にした（速度対策）

- 前段の懸念（フレーム 1 回・256 語）への対策として、SGC は**コマンドの最後の語が届いた時点（enable した時点も）で実行する**。FIFO に残るのは途中までのコマンドだけで、FIFO_FULL は enable=0 で保持している間だけ起こる。`tick` は同じ処理を呼ぶだけで残した。BUSY は途中コマンドがある間だけ立つので、窓ごとの描画先の切り替えにフレーム待ちは要らない。
- テストの前提が変わった箇所: Rust の FIFO 満杯テストは enable=0 で行う。`foundation/tests/sgc/guest.c` の「FIFO を満杯にして WOULD_BLOCK」は、264 語が一度に通ることの確認へ変えた。`fnd_sgc_submit` は 256 語ずつ分けて何度も書くので、以前は 256 語で止まっていた。
- `foundation/tests/chip8` の `test_devices_and_held_keys` はこの変更の前から失敗している（キー入力の混ざりで `echo` が `12echo` になる）。
- RTL には SGC がないので影響しない（確認済みではなく、FPGA 版は SGC 未実装という前提）。

## 第4段: guisrv を SGC 描画＋DMAC 合成へ移した

- `FB_BLIT` に `POOL`（kind 3）を追加（`color`=窓プール内の複写元オフセット、`sx`=元の stride）。DMAC と CPU の両経路。`foundation/tests/sgc` の `sgccheck p`（DMAC）／`q`（CPU）。
- guisrv（`foundation/services/gui/main.c`）: 窓ごとに窓プール（VRAM `0x240000〜0x3FFFFF`、最初の空きに置く単純な配置）へ**装飾込みの外側の矩形**の INDEX8 面を持ち、`GUIS_EXEC` のコマンドを `RECT`／`GLYPH` に変えて `/dev/sgc` へ流す（クライアント原点は面内で (1, 1+TITLE_H) ずらす）。RAM のシャドウ画面と `gui_exec`（CPU 描画）は使わない。guisrv は `gui.c` をリンクしなくなった。
- 合成: 変わった矩形を覆う最上位の窓から上だけを `FB_BLIT POOL` で fb0 へ複写（覆う窓がなければデスクトップ色を FILL してから全窓）。覆う窓から始めるのはデスクトップ色の一瞬の露出（ちらつき）を避けるため。カーソルと窓移動の枠は DATA＋KEY（`NO_KEY`=255 は透明）で上から重ねる。タイトルバーの色（フォーカス）は `draw_title` で面に描き直す。
- 落とし穴: ①`SGC_SET_TARGET` で面を切り替えるたびにクリップが残るので、`sg_target` は毎回クリップも設定する。②SGC の GLYPH は Unifont なので、gui_font（256 字）より字形が広い（全角の BMP も描ける）。③窓プールは 1.75 MiB: 全画面の背景（300 KiB）とタスクバー等を足して溢れる構成は NO_MEMORY（`GUIS_CREATE`）。解放は窓の破棄時。
- 検証: `foundation/tests/{sgc,fb,libgui,guisrv,desktop}`（VM）と `FND_MM=nommu` の guisrv／desktop。`nommu` の `guisrv` の `test_events_reach_the_client_and_the_session_ends` はこの変更の前から失敗（ゲストは passed を出し、次の `echo status=$?` の入力が届かない）。**速度は未計測**。

## 不具合: Files の行が黒くなる／文字が欠ける（第4段の修正）

- 原因: guisrv の `sg_flush` が 256 語ごとにコマンドの途中で切って `fnd_sgc_submit` を呼んだ。途中の語が FIFO に残ると空きが 256 未満になり、次の `fnd_sgc_submit` は空き分だけ入れて**黙って止まる**（`done` が要求より少ない）。戻り値を見ずに残りを捨てていたので、コマンドの語がずれて矩形や文字が欠けた。
- 修正: `sg_flush` は全語が入るまで再投入する。`sg_reserve` でコマンド単位（RECT は 6 語、GLYPH は 5 語）に切る。SGC の FIFO へ流すコードは `fnd_sgc_submit` の `done` を必ず確かめる。
- 回帰テスト: `foundation/tests/guisrv` の `test_a_request_with_more_glyphs_than_the_sgc_fifo_holds_loses_nothing`（200 文字＝800 語。切れ目になる 63／127 番目の字を見る。修正前のコードでは失敗することを確認済み）。`GUISRV_DUMP=<path>.ppm` を付けると画素の期待を外してフレームバッファを書き出す。
