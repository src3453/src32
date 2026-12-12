# fnd-gui 仕様 v0（草案）

Foundation 上の GUI ライブラリ `fnd-gui` と、最終目標の X Window System 風デスクトップ環境の設計です。草案で、実装時に [Foundation API](spec_Foundation_API.md) の該当節へ移します。

## 1. 目標と段階

1. **libgui**: 描画面（surface）、矩形・領域、文字、ウィジェット、イベント。1 つのアプリが画面全体を使う（サーバーなし）。
2. **guisrv**: ディスプレイサーバー。ウィンドウ、前後関係、入力の配送、カーソル。クライアントとは IPC で話す（X のモデル）。
3. **desktop**: タスクバー、ランチャー、ファイラ、ターミナル窓を guisrv のクライアントとして作る。

## 2. ハードウェアと Foundation の制約（設計を決める事実）

| 事実 | 影響 |
|---|---|
| 画面は 640×480 を基本にする（決定） | §3 の VDP ビットマップ追加が前提 |
| GP0 ビットマップは今 320×240 固定。640×480 にすると 2 倍に引き伸ばされる | 640×480 の INDEX8 ビットマップを追加する（§3） |
| SGC の描画面は VRAM 上にあり、INDEX8 の面・面の大きさ・クリップ矩形を持つ（[SGC 仕様](spec_SGC.md)）。画素は FIFO の図形コマンドで書き、DMAC の BitBlt で複写できる | 窓の面を窓プール（VRAM）に置き、描画は SGC、合成は DMAC に任せる（§5） |
| BitBlt は DMAC の機能（メモリ専用、Main RAM／VRAM、ROP、カラーキー）。DMAC はバスマスタなので**ユーザープロセスに付与できない** | カーネルが BitBlt を公開する（§4） |
| IPC は 1 回 4096 bytes まで、**共有メモリなし** | 窓の画素をクライアントとサーバーで共有できない。X と同様、描画要求をサーバーへ送る（§5） |
| VRAM の MMIO 付与は同時に 1 プロセスだけ（console と競合） | サーバーは VRAM を直接触らず、カーネル経由（fb0／blt）で書く |
| WAL は再配置がなく、アドレスを含む静的データ（vtable など）を持てない | libgui は静的状態なし、呼び出し側の文脈構造体を使い、ウィジェットは種別タグ＋ switch で分岐 |
| FPGA（Tang）には BitBlt も SGC もない | カーネルの BitBlt は `CAPS` が無ければ CPU コピーに落とす。guisrv は機能差を意識しない |

## 3. VDP: 640×480 INDEX8 ビットマップ

`BITMAP_COLOR_MODE` = 3（[VDP §2.2](spec_VDP.md)）。VRAM `0x130000`〜`0x17AFFF`（307,200 byte、stride 640）。CLUT は既存の 256 エントリ（先頭 64 色は SGC と共有）。選択すると合成フレームが 640×480 になる。`/dev/fb0` は `FB_SET_FORMAT` に形式 3 を足し（`fnd_fb_info` は width 640、height 480、stride 640、size 307200）、BMC の VRAM 容量に収まらなければ NO_MEDIA。

## 4. カーネル BitBlt（`/dev/fb0` の拡張）

実装済み。形式 3 と `FB_BLIT`（op `0x1105`: FILL、COPY、DATA、ROP、カラーキー）は [Foundation API §9.1](spec_Foundation_API.md) が正。DMAC の BitBlt（ch1）で実行し、無ければ CPU で同じ結果を出す。1 回の DATA は 4096 byte（記述子込み）までなので、大きな画素は行ごとに分けて呼ぶ。

## 5. guisrv とプロトコル

実装は `foundation/services/gui`（boot モジュール `guisrv`、`FND_CAP_SVC`、heap hint 2 MiB。FPGA では含めない）。プロトコルの定義は `<foundation/guisrv.h>`（クライアント用の static inline helper つき）。

- サービス名 `gui`。クライアントは `svc_lookup("gui")` の CHANNEL に `GUIS_CONNECT` を送り、自分専用の CHANNEL（a3、ハンドル転送）を得る。以降の要求はその CHANNEL に送る。CLIENT_GONE（最後のハンドルを閉じる、プロセス終了）でそのクライアントの窓をすべて破棄する。最大 8 クライアント、16 窓。
- **セッション。** 最初の窓で `/dev/fb0`（形式 3、640×480）、`/dev/sgc`（INDEX8 の面、WRITE）、`/dev/input`（GRAB）を開き、パレット（CLUT 0〜9、`GUIS_PAL_*`）を書く。最後の窓を破棄するとすべて閉じ、コンソールが戻る。fb0 か SGC を開けない（使用中、FPGA）場合の `GUIS_CREATE` は NO_MEDIA。窓の面が窓プール（1.75 MiB）に収まらなければ NO_MEMORY。
- **窓。** 位置はクライアント領域の左上（画面座標）。サーバーが SGC の窓プール（VRAM `0x240000〜0x3FFFFF`）に INDEX8 の面（装飾を含む外側の矩形。初期色 `GUIS_PAL_FACE`）を持ち、枠（黒 1 px）、タイトルバー（高さ 18、アクティブは `GUIS_PAL_TITLE`、非アクティブは `GUIS_PAL_TITLE_OFF`）、閉じるボックスを SGC で描く。窓は 1〜640 × 1〜480。
- **描画。** `GUIS_EXEC`: クライアントが libgui で記録したコマンド列（`guis_exec_header` ＋ `gui_cmd` 配列 ＋ 文字列領域、4096 byte まで）と窓座標のクリップ矩形を送り、サーバーが各コマンドを SGC のコマンド（`RECT`、`GLYPH`）に変えて窓の面へ描く（`SET_TARGET`／`SET_CLIP` で面とクリップを選ぶ。CPU は画素に触れない）。文字は SGC の Unifont（8 画素/セル、U+0800 以降は 2 セル）で、BMP の全角も描ける。flags の `CLEAR`（＋ bg 色）はクリップを先に塗る。`guis_present`（header）が 4096 byte ごとに分けて送る。`text_off + text_len` が文字列領域を出るコマンドは BAD_ARG で、何も実行しない。
- **合成。** RAM のシャドウ画面は持たない。変わった矩形を、デスクトップ色（`GUIS_PAL_DESKTOP`、その矩形を覆う窓があれば省く）、窓を下から上へ、の順に、窓の面から `FB_BLIT`（POOL、DMAC の複写）で画面へ直接組み立てる。矩形を丸ごと覆う窓があればそれより下は省くので、デスクトップ色は見えない。カーソル（12×16 の矢印）と窓移動の枠は、組み立てた矩形の上に `FB_BLIT`（DATA＋カラーキー）で重ねる。移動は旧位置を組み直し、新位置にカーソルを重ねる。
- **入力。** セッション中は 1 tick ごとに `/dev/input` の状態を読む（受信のタイムアウトが 1 tick）。マウスの位置は画面座標（0〜639、0〜479）。左ボタンの押下: 一番上の窓の閉じるボックス → `CLOSE` イベント、タイトルバー → ドラッグ開始（窓を移動）、クライアント領域 → `MOUSE_DOWN`。どれも窓を前面に出してフォーカスを移す。ボタンを押している間はその窓がマウスを捕捉し、`MOUSE_MOVE`／`MOUSE_UP` を窓座標で送る。キーボードはフォーカス窓へ `KEY_DOWN`／`KEY_UP`（HID usage）。
- **イベント。** `GUIS_NEXT_EVENT`: クライアントごとに 32 件のキュー（溢れたら新しいものを捨てる）。`a0` = 0 は待たずに WOULD_BLOCK、`FND_FOREVER` は届くまで待つ（1 クライアントにつき 1 件だけ待てる。2 件目は WOULD_BLOCK）。種類: `MOUSE_MOVE`／`MOUSE_DOWN`／`MOUSE_UP`／`KEY_DOWN`／`KEY_UP`／`CLOSE`（クライアントが破棄するかを決める）／`FOCUS`。
- **窓の移動（枠のみ）。** タイトルバーのドラッグ中は窓を動かさず、移動先の外枠（2 px、黒白の市松）だけをカーソルと同様に出力へ重ねる（シャドウには描かない）。ボタンを離したときに窓が移動する。ドラッグ中の窓が破棄されたら枠も消える。
- **窓フラグ。** `GUIS_CREATE` の a3 は `flags << 16 | h`。`GUIS_WF_BARE`（装飾なし、クライアント領域がそのまま窓。フォーカスを取らない）、`GUIS_WF_TOP`（常に他の窓より上）、`GUIS_WF_BACK`（常に下）。前面化は同じ層の中だけで順序を変える（TOP と BACK は同時に付けられない）。タスクバー、メニュー、背景はこの 3 つで作る。
- **窓の一覧。** `GUIS_LIST` は装飾つきの窓（BARE を除く、下から上）の `guis_winfo`（id、focused、title）を返す。`GUIS_WATCH`(1) したクライアントには、窓の作成・破棄・フォーカス変更のたびに `GUIS_EV_WINDOWS` が届く（再取得の合図）。`GUIS_ACTIVATE`（任意のクライアントの装飾つき窓を前面に出してフォーカスを渡す）でタスクバーが窓を切り替える。
- v0 の制限: 窓のリサイズ、最小化、キーの文字変換（HID usage のまま）、マウスのホイール、窓ごとのカーソル形状、複数クライアントの CPU 公平性は未実装。

## 6. libgui（クライアント側）

### 6.1 モデル：即時モード、イベント駆動、差分転送

- **即時モード（IMGUI）。** アプリは UI 関数を呼び、ウィジェット関数の戻り値（クリックされたか）で状態を更新する。ウィジェットの木や callback は持たない。理由: WAL は vtable などアドレスを含む静的データを持てず、ヒープも小さく、`/dev/input` の pressed／released がそのまま入力モデルになる。
- **イベント駆動（reactive）。** 毎フレーム描き直さない。入力が前回から変わった、`gui_request_frame` があった、`gui_invalidate` があった、の場合だけ UI 関数を走らせる（`gui_wants_frame`）。何もなければ CPU を使わない。
- **差分転送。** UI 関数は描画コマンド列とウィジェット群（group: ID、内容のハッシュ、外接矩形）を作る。`gui_end` が前回の group と ID で突き合わせ、新規・消滅・ハッシュ変化・矩形変化の group の外接矩形を damage にする（最大 `GUI_MAX_DAMAGE` 個、超えたら 1 つの外接矩形にまとめる）。サーバーへは damage に掛かるコマンドだけを送る。painter order（描画順）だけが変わった場合は検出しないので、アプリが `gui_invalidate` を呼ぶ。
- **メモリは呼び出し側。** `gui_ctx` は固定長の配列だけを持つ構造体（約 12 KiB、`GUI_MAX_CMDS` 256、`GUI_MAX_GROUPS` 128、文字列 4096 byte、状態 64 個）で、アプリが static か stack に置く。ライブラリは静的状態を持たない。

### 6.2 API の形（v0）

```c
gui_init(ctx, w, h, &theme, &font);       /* font: 8x16、256 glyph × 16 byte */
if (gui_wants_frame(ctx, &input)) {
    gui_begin(ctx, &input);
    gui_layout(ctx, x, y, GUI_VERTICAL);
    gui_label(ctx, "Hello");
    if (gui_button(ctx, "OK")) { ... }
    gui_checkbox(ctx, "Enable", &flag);
    gui_end(ctx);                          /* damage を確定 */
    n = gui_damage(ctx, rects, max);
    gui_render(ctx, &surface, &rect);      /* ソフトウェア描画（サーバーも同じ関数を使う） */
}
```

- ID は文字列の FNV-1a と `gui_push_id`／`gui_pop_id` の列の合成。同じ ID が 1 フレームに 2 回出たら後のものは無視されうる（アプリが push_id で分ける）。
- 状態（hot、active、フォーカス）は ID をキーに `gui_ctx` が持つ。長い状態（テキスト編集のカーソルなど）は ID に紐づく状態スロットに置く。
- レイアウトは v0 では縦・横の単純なカーソル（`gui_layout`、`gui_next_rect`）。
- 描画は INDEX8 の `gui_surface`（ポインタ、幅、高さ、stride）。クリップ矩形つき。フォントは呼び出し側が渡す（Unifont ROM は CPU から読めない）。v0 は幅 8 の 1 byte 文字のみで、全角は後続。
- ウィジェット: label、button、checkbox、（後続）slider、textbox、list、scrollbar、menu。

### 6.3 WAL「gui」1.2（`/lib/gui.1.wal`）

実装済み。`foundation/lib/gui`（`gui.c`、`gui.exports`、`build.py`）で、他の WAL を import しない純計算の WAL。利用側は `--import-wal` に `fnd` と `gui` を指定する（描画結果を `/dev/fb0` へ送るなら `fnd` が要る）。export は `libgui.h` の関数のすべて（`gui_init`〜`gui_render`）で、引数・戻り値は 32 ビットの整数とポインタだけ。構造体の値渡し・値返しはしないので、矩形を返す `gui_next_rect` は出力先のポインタを取る。`gui_ctx` は約 12 KiB なので利用側が static か heap に置く（WAX の stack は小さい）。ABI を変えるときは `gui.exports` の末尾にだけ足す。1.1 で `gui_set_font`、`gui_text_width_c`、`gui_set_button_style` を足した（§6.5）。1.2 で、位置を呼び出し側が決める `gui_panel`（枠付きの塗り矩形）と `gui_text`（任意位置の文字列。`""` は何も描かないがグループは残るので、消えた文字は damage になる）を足した（advge のメッセージ窓と選択肢が使う。[advge 仕様](spec_Foundation_advge.md)）。Foundation への組み込みは `boot/build.py --libs`（既定で全部）で、`launcher.py` の説明にも載る。

### 6.4 シーン構築型の位置づけ

デスクトップシェルや定型ダイアログのように、レイアウトを宣言したいものは、将来「レイアウトファイル → 即時モードの呼び出し列」へ展開する層を足して扱う。同じコマンド列・damage の仕組みを使うので、プロトコルは変わらない。


### 6.5 TrueType フォント（guisrv、stb_truetype ＋ SGC BLIT）

実装済み（サーバー、libgui、デスクトップ）。`/etc/gui.conf` で指定した TTF を stb_truetype で描き、SGC の `BLIT`（[SGC 仕様](spec_SGC.md)）で窓の面へ複写する。

- **設定。** `/etc/gui.conf`（行ごと。`#` はコメント）。`font <id> <path> <px>`（id 1〜4、px 8〜40）と `atlas <KiB>`（既定 256、16〜1024）、`antialias 0`（グリフの縁を二値化する。既定 1）、`jit_only 1`（ASCII の事前描画をやめ、全グリフを初回使用時に描く。起動は速いが最初の描画が遅い。既定 0）。最初に必要になった時（最初の窓か `GUIS_TEXT_METRICS`）に 1 度だけ読む。読めない・不正な項目は無視し、フォントが 1 つもなければ従来どおり Unifont だけ。TTC は先頭のフォント。TTF は guisrv のヒープ（6 MiB）に載る。
- **キャッシュ。** 8 bit アルファのセルを、窓プール（VRAM `0x240000〜0x3FFFFF`）の**末尾**に置いた atlas へ並べる（窓の面は atlas の手前まで）。ASCII（0x21〜0x7E）はセッション開始時に描いて固定し、それ以外の BMP 文字は最初に描かれた時に JIT で描いて、最も長く使われていないスロットを再利用する（LRU）。スロットごとに送り幅 `adv`、`xoff`／`yoff`（ペン位置・行頭からのビットマップ左上）、`w`／`h` を保持し、空白と ASCII の送り幅は表で持つ。セルは `(px + px/4 + 1) × (ascent + descent + 2)` で、ビットマップがセルより大きければ切る。atlas はフォントの数で等分する。
- **描画。** `gui_cmd.reserved0` にフォント id（0 は Unifont、既定）を入れた `GUI_OP_TEXT` を、サーバーが glyph ごとの `BLIT` にする。アルファは bg→fg の **8 段のランプ**（CLUT 16 以降、最大 30 組、超えたら古い組を書き換え）の添字になる。bg は同じ要求の中で原点を含む直前の `RECT` の色（なければ `GUIS_PAL_FACE`、`CLEAR` 付きならその色）。`GUIS_PAL_*`（0〜9）以外の色はランプを作れないので、アルファ 1 以上を fg 一色で塗る。カーニングと合字はしない。
- **libgui。** `gui_ctx` が `ttf`（フォント id）、`line_h`、`ascent`、`wide`、`adv[256]`（U+0000〜U+00FF の送り幅。それ以上は `wide`＝1 em）を持つ。`guis_use_font(g, &ctx, id)`（`GUIS_FONT_INFO`）がサーバーから取って `gui_set_font` に渡す。id に `GUIS_FONT_UI`（0xFFFF）を渡すと `/etc/gui.conf` の `ui_font <id>`（既定は読めた最小の id）になり、フォントが 1 つもなければ Unifont のまま（ctx は変わらない）。以後 `gui_label`／`gui_button`／`gui_checkbox` は `gui_text_width_c` と `line_h` で並べ、`OP_TEXT` の `reserved0` にフォント id を入れる（damage のハッシュにも入る）。`gui_set_button_style(ctx, min_w, left)` はボタンの最小幅と文字の寄せ（0: 中央、1: 左 8 画素）で、Unifont では空白詰めでそろえていた幅を、空白が狭い TrueType でもそろえるのに使う。非 ASCII の幅は近似（U+0100 以上は 1 em）。
- **デスクトップ。** `desktop`・`calc`・`about`・`files` は `GUIS_FONT_UI` を使う。窓やタスクバー・メニューの高さは `line_h` から決める（Unifont のときは従来と同じ値）。`terminal` は 64×20 の等幅の文字画面なので Unifont のまま。
- **幅。** `GUIS_TEXT_METRICS`（`guis_text_metrics`）が UTF-8 の幅・行の高さ・ascent を返す（font 0 は 8 画素/セル、U+0800 以降 2 セル、高さ 16）。キャッシュにある文字はスロットの `adv`、なければ描かずにフォントの値から出す（キャッシュはしない）。
- 未決: ターミナルのフォント、非 ASCII の正確な幅（libgui は 1 em と見なす）、フォントがない文字（.notdef が出る。Unifont への fallback なし）、日本語フォントの供給。

## 7. 実装順（各段階を testbench で検証）

0. （完了）VDP のモード 3 と `/dev/fb0` の形式 3。
1. （完了）カーネル `FB_BLIT` と C の `<foundation/fb.h>` helper。DMAC 経路と CPU 経路を同じ参照モデルで検証。
2. （完了）libgui の即時モード API と WAL。
3. ウィジェットの拡張（slider、textbox、list など）。
4. （完了）guisrv（複数窓、重なり、前面化、ドラッグ、イベント、カーソル）。
5. デスクトップシェル。（完了）`/bin/desktop`（背景のアイコン、タスクバー、Start メニュー、窓ボタン）と応用 `/bin/calc`、`/bin/about`。いずれも libgui（WAL「gui」）を使う guisrv のクライアントで、`fnd_proc_exec` で起動する。ターミナル（`/bin/terminal`: 64×20 の文字画面と行エディタ、組み込み `cd`/`clear`/`exit`/`help`、他は `/bin/<name>.wax` を pty 上で実行（実行中のキーは pty へ送る）、Ctrl+C で停止）とファイラ（`/bin/files`: ディレクトリ一覧、Up、ページ送り、ディレクトリへ移動、`.wax` を起動）。（未）本物の Foundation シェルの端末化（シェルがコンソールのキー入力を直接読むため。pty 相当が要る）、ターミナルのスクロールバック・色・UTF-8 表示、ファイラの作成・削除・コピー、マウスが窓の外へ出たときのホバー解除、メニュー外クリックでの自動クローズ（今は背景のクリックのみ）。

## 8. テスト

画面の比較は testbench の `--dump-framebuffer`（PPM）と、シェルテストと同様の golden で行う。マウス・キーは `--mouse`／`--pad`／`--type`。

## 9. 未決事項

- ハードウェアカーソル（VPU の 2D クアッド、PCG 重ね、別 GP のスプライトのどれか）。
- 日本語フォントの供給（FS 上の TTF を `/etc/gui.conf` で指定する形は §6.5。同梱するフォントと、libgui の組版は未定）。
- ダブルバッファ（VDP に VBlank ラッチがないため、テアリングの許容範囲）。
- FPGA の RTL に 640×480 ビットマップと BitBlt を入れるか。
