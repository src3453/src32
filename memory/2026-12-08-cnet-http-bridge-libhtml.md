---
name: cnet-http-bridge-libhtml
description: CNET HTTP bridge (host proxy over L3P socket 80, TLS on the bridge) and libhtml (pure-C HTML parser/layout), first steps of the Foundation WWW browser
metadata:
  type: project
---

# CNET HTTP ブリッジと libhtml（WWW ブラウザの第一歩）

仕様は `doc/spec_NET_http.md` と `doc/spec_Foundation_html.md`。ブラウザ本体（GUI アプリ）は未着手。

## ブリッジ（`tools/http-bridge/http_bridge.py`）

- node `0xFF04`、L3P ストリームのソケット `80`。1 ストリーム 1 要求。要求は絶対 URL の HTTP/1.0、応答は HTTP/1.0（`Content-Length` つき）。**TLS の暗号化・復号と証明書検証、リダイレクト（5 回まで、毎回 `--allow` を確認）、gzip／chunked、text の UTF-8 化はすべてブリッジ**。CNET 側は平文。
- エラーは RESET ではなく通常の応答（400/403/413/502/504）。RESET は L3P 自身の拒否（BUSY）と要求の頭が来ないときだけ。
- 本文は `--max-body`（既定 1 MiB）で切り、`X-Bridge-Truncated: 1`。Cookie と Authorization は第 1 版では渡さない。
- Windows では閉じたポートへの接続が拒否でなくタイムアウトになり、テストでは 502 か 504 のどちらも許す。
- `Stream`・`allowed`・`Aborted` は `tools/cnet-bridge/cnet_bridge.py` から import している（`sys.path` に両方を足す）。

## libhtml（`foundation/lib/html/html.c`）

- 純粋計算（メモリは呼び出し側、静的状態なし、コールバックなし）。ホストの C コンパイラで `foundation/tests/html/host.c` を動かせる（`HOST_CC` で指定。PATH に cc がない Windows では `C:\Program Files\LLVM\bin\clang.exe`）。
- WAL `html` 1.0 は何も import しない。`foundation/boot/build.py` の `LIBS` に追加済みで、`/lib/html.1.wal` として入る（使うコマンドはまだない）。
- `libhttp`（`foundation/lib/http/http.c`）は WAL ではなくソースライブラリ。`http` コマンドとブラウザが l3p を import したうえでリンクする（fnd + cnet + l3p は 8 領域を超えるので `lib/cnet/cnet.c` もリンクする、telnet と同じ）。
- 日本語: 全角はどの文字の間でも改行できる。行頭禁則は「前の行に残す」（1 文字はみ出す）方式。
- 落とし穴: `put_piece` で語を既存の項目に足すとき、増やすのは **バイト数**（空白 1 byte）で、ピクセル幅ではない（最初に取り違えて `len` が壊れた）。
- 未実装: CSS、画像、フォーム送信、`rowspan`、スクリプト。

## ブラウザ `browse`（`foundation/bin/browse.c`、同日追加）

- ウィンドウは `gui_cmd` を `GUIS_EXEC` で直接送って描く（libgui の WAL を import しない）。l3p を import し、libhtml・libhttp・cnet.c はリンク。`heap=0x80000`（`fnd_mem_alloc` で本文・文書木・表示項目を確保）、スタック 0x8000。
- テストは `foundation/tests/browse`。`BROWSE_DUMP=x.ppm` でスクリーンショットを残せる。ウィンドウのクライアント領域は (20, 30)。
- ツール: Bash ツールの heredoc では `\n` が `
` に減る。テストに `'...\n'` を書くときは Python から `chr(92)` で書く（`--type` に本物の改行が渡ると "no key for '
'" で落ちる）。
- LLVM 22.1.8 の Windows 版には lld がない。ホストのテストは `-fuse-ld=link`（test_html.py が自動で付ける）。
- 未実装: スタートメニューへの登録（desktop のテストがピクセル位置に依存するので触っていない）、CSS、画像、フォーム、`#fragment`。
