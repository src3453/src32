# libhtml 仕様（HTML のパーサとレイアウトエンジン）

> **状態: 第 1 版（HTML のみ）を実装済み。** 実装は `foundation/lib/html/html.c`、公開ヘッダーは `foundation/include/foundation/libhtml.h`、WAL は `html` 1.0（`/lib/html.1.wal`、export は `html.exports`）、テストは `foundation/tests/html`（ホスト）です。CSS、スクリプト、画像、フォームの送信は未実装で、WWW ブラウザ（`foundation/bin` の GUI アプリ、予定）の下回りとして作りました。通信は [CNET HTTP ブリッジ](spec_NET_http.md) が受け持ちます。

## 1. 方針

- libgui と同じ**純粋な計算**です。デバイス、確保、静的な状態、関数ポインタを持たず、メモリは呼び出し側が渡します。WAL は何も import しません。
- 入力は **UTF-8** です。HTTP ブリッジが `text/*` を UTF-8 に変換するので、ライブラリは文字コードを扱いません（BOM は読み飛ばします）。
- 3 段です。`html_parse`（文書木）→ `html_layout_page`（表示リスト）→ `html_emit`（libgui の `gui_cmd`）。ページ内の位置から `<a>` を引く `html_hit` もあります。
- 表示リストはページ座標（スクロール前）です。スクロールと再描画は呼び出し側が `html_emit` の `scroll_y` で行います。

## 2. パーサ

`html_parse(doc, mem, size, src, len)`。`mem` は 4 byte 境界の配列で、ノード（30%）、属性（20%）、文字列（50%）に分けて使います。足りなければ `doc->overflow` を立て、入った分だけの木を返します（目安は入力 1 byte あたり 2 byte 強）。

- トークン: 開始・終了タグ、属性（`"…"`・`'…'`・引用符なし、名前は小文字に正規化）、コメント、`<!DOCTYPE>`・`<?…>`（読み捨て）。
- 文字参照: 数値（`&#65;`・`&#x41;`、0x80–0x9F は windows-1252 として扱う）と、Latin-1 全部、よく使う記号・ギリシャ文字・矢印・引用符などの名前つき参照（約 150 個）。`;` の省略を許します。未知の `&…` はそのままの文字です。
- `script`・`style`・`title`・`textarea`・`iframe` は、対応する終了タグまでを生のテキストとします（`title`・`textarea` は文字参照を展開）。
- 暗黙の終了（HTML の仕様の主要部分）: `p` は `div`・`ul`・`h1–h6`・`pre`・`table` などのブロックの開始で閉じる。`li`・`dt`・`dd`・`option`・`tr`・`td`・`th`・`thead`・`tbody`・`tfoot` は同じ種類の兄弟の開始で閉じる（`ul`・`dl`・`table` を越えない）。`a` の中の `a` は前の `a` を閉じる。`head` は本文の要素で閉じる。
- 終了タグは、開いている同名の要素まで閉じます（`<b><i></b>` は `i` も閉じる）。`table`・`td`・`th` の外へは越えません。開いていない終了タグ、`</html>`・`</body>` は無視します。未知のタグは要素 `UNKNOWN`（名前は `node.text`）として木に入り、終了タグは名前で照合します。`<foo/>` は子を持ちません。
- 深さは 48 までです。それより深い要素は兄弟として並びます。
- 木はノード番号（0 が文書）で参照します。ポインタを持たないので、メモリを移してもかまいません。`html_attr_get(doc, node, "href")` が属性値（NUL 終端）を返します。

## 3. レイアウト

`html_layout_page(doc, metrics, width, out)` は幅 `width`（px）のページを組み、高さを返します。`out` の `items`・`text` は呼び出し側のバッファで、足りなければ `overflow` を立てます。

**フォントの情報**（`html_metrics`）は、本文・大・特大の 3 種です。それぞれ U+0000–U+00FF の送り幅（`adv[256]`）、それ以外の文字の送り幅（`wide`、全角）、行の高さ、ascent、表示サーバーのフォント番号を持ちます。`font[1]`（h2・h3）と `font[2]`（h1）の `line_h` が 0 なら本文のものを使います。コールバックを使わないので、WAL からも同じに呼べます。`guis_use_font` と同じ値（`GUIS_FONT_INFO`）を詰めれば足ります。

**表示項目**（`html_item`）は種類（TEXT・RECT・FRAME・BOX）、色の種類（本文・リンク・罫線・コード）、スタイル（太字・斜体・下線・取り消し線・等幅）、フォント番号、位置と大きさ、ベースライン、文字列、リンク先の `<a>` を持ちます。同じスタイルで続く語は 1 項目にまとめます。

| 要素 | 扱い |
|---|---|
| `p` `div` `section` `article` `nav` `header` `footer` `main` `aside` `figure` `form` `fieldset` `center` ほか | ブロック。`p`・`address`・`figure` は上下に 10 px の余白（隣の余白とは重ねる）。`center` と `align="center\|right"` は行の中央・右寄せ |
| `h1`–`h6` | 太字、`h1` は特大、`h2`・`h3` は大のフォント。余白 14／12 px |
| `ul` `ol` `li` | 28 px のインデント。印は `•`・`◦`・`▪`（深さで変わる）と `1.`（`ol`、`start` に対応）。印は最初の行の左にぶら下がる |
| `dl` `dt` `dd` | `dt` は太字、`dd` は 32 px のインデント |
| `blockquote` | 28 px のインデントと左の縦線 |
| `pre` | 空白と改行をそのまま、等幅、折り返さない（`content_w` がページ幅を超える）。直後の改行は 1 つ捨てる。タブは 8 桁 |
| `hr` | 幅いっぱいの 2 px の線 |
| `br` | 改行（空の行にも 1 行分の高さ） |
| `a[href]` | リンク色と下線。折り返した各項目に `link` が付く |
| `b` `strong` `th` / `i` `em` `cite` `var` `dfn` `address` / `u` `ins` / `s` `strike` `del` / `code` `tt` `kbd` `samp` / `q` | 太字／斜体／下線／取り消し線／等幅（コード色）／前後に “ ” |
| `img` | `[alt]` の枠つきの箱（画像は第 1 版では読み込まない） |
| `input` `textarea` `select` `button` | 枠つきの箱（値・ボタンの文字を中に表示）。`type=hidden` は出さない。送信は未実装 |
| `table` | §3.1 |
| `head` `script` `style` `title` `meta` `link` `noscript` `template` `iframe` `object` `svg` `canvas` `audio` `video` ほか | 表示しない |

**行の折り返し**: 空白は 1 つにまとめ、行頭と行末の空白は捨てます。語は空白で切り、**全角の文字（U+2E80–U+9FFF、ハングル、全角形ほか）はどの文字の間でも切れます**。行頭禁則（`、。，．）」』】！？ー…`、小書きの仮名など）の文字は前の行に残します（1 文字ぶんはみ出す）。行より長い語は文字の間で切ります。

### 3.1 表

`border`（0 でなければ 1 px の罫線）、`cellpadding`（既定 2）、`cellspacing`（枠なし 2、枠あり 0）、`width`（px か %）、`align=center`、セルの `colspan`・`align`、`caption` に対応します。列の幅は各セルの 1 行の幅（最大内容幅）を基準にし、合計が表の幅を超えるときだけ比例して縮めます。`width` があるときはその幅に合わせて比例して広げます。`th` は太字・中央です。`rowspan`、`valign`、入れ子の表の最小幅の計算は第 1 版にはありません（入れ子の表は書けます）。

## 4. 描画

`html_emit(lay, metrics, palette, scroll_y, view_h, cmds, max_cmds, text, text_cap, &next)` は、表示範囲に掛かる項目を libgui の `gui_cmd`（RECT・FRAME・TEXT）にします。`palette[HTML_C_*]` は CLUT の番号です。太字は 1 px ずらして二重に描き、下線と取り消し線は 1 px の RECT にします。コマンドの配列かテキスト領域が一杯になると止まり、`*next` が続きを指します（`guis_present` へ送って繰り返す）。

`html_hit(lay, x, y)` はページ座標の位置にある `<a>` の要素番号（なければ `HTML_NONE`）を返します。`href` は `html_attr_get` で読み、`Content-Location` を基準に絶対化するのは呼び出し側（ブラウザ）です。

## 5. 将来

CSS（`style`・`<link>`・`style=` の一部）、画像（BMP／stb）、フォームの送信、`rowspan`、ブラウザ本体（アドレス欄、戻る／進む、スクロール、リンクのクリック）。`html_item` と `html_metrics` は、サイズの種類や色を増やすときに末尾へ足します。
