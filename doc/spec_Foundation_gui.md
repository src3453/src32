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
| SGC は描画面を読み戻せず、クリップ矩形も BitBlt もない。画素は FIFO の図形コマンドだけで書く | 窓の中身の保持には使えない。SGC は「窓の外側の装飾・カーソル・HUD」用 |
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

- サービス名 `gui`。`svc_register("gui")` し、クライアントは `svc_lookup` で CHANNEL を得る。
- 窓の画素はサーバーが持つ（窓ごとの backing store、INDEX8）。クライアントは `GUI_DRAW`（矩形、線、文字列、画素列、ブリット）の列を送り、サーバーが窓の surface に描いて、窓の可視領域だけを VRAM へ BitBlt する（再描画の損傷領域 = damage rect で最小化）。
- 窓の重なりは可視領域（矩形リスト）で管理する。窓の移動・前面化は backing store から可視領域だけ転送する（クライアントの再描画なし）。
- イベント（キー、マウス、窓のフォーカス・リサイズ・閉じる、再描画要求）はクライアントごとのキューに積み、`GUI_NEXT_EVENT` で取る。入力は `/dev/input` を GRAB して一手に受ける。
- カーソルは先にソフトウェアで描く（保存・復元は BitBlt）。SGC スプライトは FIFO 図形の下に描かれるので、窓や装飾に隠れる。ハードウェアカーソルは §9 の未決事項。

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

### 6.3 WAL「gui」1.0（`/lib/gui.1.wal`）

実装済み。`foundation/lib/gui`（`gui.c`、`gui.exports`、`build.py`）で、他の WAL を import しない純計算の WAL。利用側は `--import-wal` に `fnd` と `gui` を指定する（描画結果を `/dev/fb0` へ送るなら `fnd` が要る）。export は `libgui.h` の関数のすべて（`gui_init`〜`gui_render`）で、引数・戻り値は 32 ビットの整数とポインタだけ。構造体の値渡し・値返しはしないので、矩形を返す `gui_next_rect` は出力先のポインタを取る。`gui_ctx` は約 12 KiB なので利用側が static か heap に置く（WAX の stack は小さい）。ABI を変えるときは `gui.exports` の末尾にだけ足す。Foundation への組み込みは `boot/build.py --libs`（既定で全部）で、`launcher.py` の説明にも載る。

### 6.4 シーン構築型の位置づけ

デスクトップシェルや定型ダイアログのように、レイアウトを宣言したいものは、将来「レイアウトファイル → 即時モードの呼び出し列」へ展開する層を足して扱う。同じコマンド列・damage の仕組みを使うので、プロトコルは変わらない。

## 7. 実装順（各段階を testbench で検証）

0. （完了）VDP のモード 3 と `/dev/fb0` の形式 3。
1. （完了）カーネル `FB_BLIT` と C の `<foundation/fb.h>` helper。DMAC 経路と CPU 経路を同じ参照モデルで検証。
2. libgui のローカル surface と描画 API（ホスト C でも単体テストできるよう分離）。
3. ウィジェットと、全画面 1 アプリの GUI デモ。
4. guisrv（単一クライアント → 複数窓、重なり、前面化、ドラッグ）。
5. デスクトップシェル（タスクバー、ランチャー、ターミナル窓、ファイラ）。

## 8. テスト

画面の比較は testbench の `--dump-framebuffer`（PPM）と、シェルテストと同様の golden で行う。マウス・キーは `--mouse`／`--pad`／`--type`。

## 9. 未決事項

- ハードウェアカーソル（VPU の 2D クアッド、PCG 重ね、別 GP のスプライトのどれか）。
- 日本語フォントの供給（FS 上のファイルか、カーネルから読むか）。
- ダブルバッファ（VDP に VBlank ラッチがないため、テアリングの許容範囲）。
- FPGA の RTL に 640×480 ビットマップと BitBlt を入れるか。
