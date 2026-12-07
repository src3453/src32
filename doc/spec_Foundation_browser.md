# Foundation WWW ブラウザ `browse`

> **状態: 第 1 版を実装済み（HTML のみ）。** ソースは `foundation/bin/browse.c`、テストは `foundation/tests/browse/test_browse.py` です。デスクトップのスタートメニューにはまだ入れていません（ターミナルかシェルから `browse [URL]`）。

## 構成

```
browse ── libhttp ──L3P（ソケット 80）── HTTP ブリッジ ──HTTPS── Web
   └──── libhtml（リンクして使用）── gui_cmd ── 表示サーバー gui
```

- 通信は [CNET HTTP ブリッジ](spec_NET_http.md)（既定 `.FF04:80`）に任せます。HTTPS の暗号化と復号、リダイレクト、圧縮の展開、UTF-8 への変換はブリッジが行い、ブラウザは平文の HTTP/1.0 だけを扱います。
- HTML は [libhtml](spec_Foundation_html.md) で解析・レイアウトします。純粋な計算なので WAL にせずソースをリンクします（プログラムの import は fnd と l3p だけ）。
- ウィンドウ（600x420）は libgui のウィジェットを使わず、`gui_cmd` を直接送って描きます。ツールバー（戻る・進む・再読み込み・アドレス欄）、ページ領域、スクロールバー、ステータス行です。フォントは表示サーバーの UI フォント（`GUIS_FONT_UI`）で、`GUIS_FONT_INFO` の送り幅を libhtml に渡します。

## 操作

| 操作 | 動き |
|---|---|
| アドレス欄に入力して Enter | 読み込み。スキームがなければ `https://` を補う |
| Ctrl+L／アドレス欄をクリック | アドレス欄にフォーカス（←→ Home End Delete Backspace で編集、Esc でやめる） |
| リンクをクリック | `Content-Location` を基準に絶対 URL にして読み込む。ホバー中は URL をステータス行に出す |
| ↑ ↓ PageUp PageDown Space Home End | スクロール（アドレス欄にフォーカスがないとき） |
| スクロールバーのクリック・ドラッグ | スクロール |
| Backspace／Alt+←／Alt+→／F5、ボタン | 戻る／戻る／進む／再読み込み |

履歴は 16 件で、戻るときはスクロール位置を復元して再取得します（キャッシュはありません）。`text/html` は HTML、他の `text/*` は等幅の素のテキスト（`html_parse_text`）で表示し、画像などは「表示できない」ページにします。失敗（ブリッジが応答しない、403 など）はページとして表示します。読み込み中は操作を受け付けません（同期読み込み）。

## 制限（第 1 版）

CSS、画像、フォーム送信、スクリプト、Cookie、ページ内リンク（`#fragment`）への移動、日本語などの入力（アドレス欄は ASCII）、見出しの大きさの違い（フォントが 1 種類のとき）。ページは本文 96 KiB、文書木 160 KiB、表示項目 2400 までで、超えた分は切れます（ステータス行に表示）。
