# CNET HTTP ブリッジ仕様

> **状態: 第 1 版を実装済み。** ホストのブリッジは `tools/http-bridge/http_bridge.py`、Foundation のクライアントは `foundation/bin/http.c`（`http` コマンド）と `foundation/lib/http`、テストは `tools/http-bridge/test_http_bridge.py` と `foundation/tests/http/test_http.py` です。WWW ブラウザ（`libhtml` を使う）の下回りとして 2026-12-08 に追加しました。

## 1. 目的と方針

CPT32 には TCP/IP も TLS もありません。このブリッジは、ホストの Python プログラムが CNET セグメント上の 1 ノードとして振る舞い、CPT32 の代わりに HTTP／HTTPS の要求を出して、結果を CNET 越しに返します（[spec_NET.md](spec_NET.md) §10 の「TCP/IP ブリッジ」の一つ。TCP をそのまま通す telnet／SSH 用のブリッジは [spec_NET_bridge.md](spec_NET_bridge.md)）。

```
Foundation のアプリ ──L3P のストリーム（§3）── HTTP ブリッジ ──HTTP / HTTPS── Web サーバー
```

ゲストが TLS・リダイレクト・圧縮・文字コードを扱わなくて済むように、ブリッジが次を代行します。

- **TLS**: `https://` はブリッジが証明書を検証して接続します。ゲストへは平文の応答を返します。
- **リダイレクト**: 301・302・303・307・308 をブリッジが 5 回まで追います（毎回 `--allow` を確かめます）。最終 URL は応答の `Content-Location` に入ります。
- **圧縮・chunked**: `Content-Encoding`（gzip・deflate）と `Transfer-Encoding: chunked` を展開し、`Content-Length` つきの 1 本の本文にします。
- **文字コード**: `text/*` の本文は UTF-8 に変換し、`Content-Type` の charset を `utf-8` にします（§5）。

カード、ホストの物理層、Foundation のカーネルは変えません。ストリームの信頼性は L3P（[spec_NET_L3P.md](spec_NET_L3P.md) §6）が受け持ちます。接続先の制限はブリッジの責任です（§7）。

## 2. アドレスと既知の値

| 項目 | 値 |
|---|---|
| ブリッジのノード | 既定 `0xFF04`（予約ノード `0xFF00–0xFFFE`、spec_NET §2）。`--node` で変更できる |
| ブリッジのソケット | `80` |
| PROTO | `0x04`（L3P）。L3P のストリーム（KIND 2） |
| クライアントのソケット | 動的割当（`128–254`） |

ブリッジは自分のノードへの PROBE に IN_USE を返し、ソケット 4 のエコーにも応答します（`cnet ping .FF04`）。

## 3. 接続（L3P のストリーム）

1 回の問い合わせは、クライアントがソケット 80 へ開く L3P のストリーム 1 本です。**1 本のストリームで要求は 1 つ**で、応答の後にブリッジが FIN を送ります（HTTP/1.0 の `Connection: close` と同じ）。

1. クライアントはストリームを開き、要求（§4）を送ります。要求の送信が終わったら FIN を送ってもかまいません（ボディがなければ送らなくてもよい）。
2. ブリッジは応答（§5）を送り、FIN を送ります。
3. クライアントは応答の末尾（FIN）まで読み、CLOSE で結合を終えます（spec_NET_L3P §4.4）。

エラーも通常の応答として返します（§6）。RESET は L3P 自身の拒否（同時接続数の上限 `BUSY` など）と、要求の頭が 30 秒以内に届かなかったときだけです。

## 4. 要求

HTTP/1.0 の要求の書式から、次の点だけを変えたものです。

```
GET http://example.org/index.html HTTP/1.0
Accept: text/html
Accept-Language: ja

```

- 要求行は `METHOD URL HTTP/1.0` で、**URL は絶対 URL**（`http://` か `https://`、UTF-8 で 2048 byte まで）です。メソッドは `GET`・`HEAD`・`POST` です。
- 行の終わりは CR LF でも LF だけでもかまいません。空行で頭が終わり、頭の合計は 8 KiB までです。
- ボディがあるのは `POST` だけで、`Content-Length`（64 KiB まで）が必須です。
- ブリッジが外へ渡す要求ヘッダーは `Accept`、`Accept-Language`、`Content-Type`、`Referer`、`If-Modified-Since`、`If-None-Match`、`User-Agent` だけです。他は捨てます。`User-Agent` を省くと `CPT32-HTTP-Bridge/1` を使います。`Accept-Encoding`、`Host`、`Connection` はブリッジが決めます。`Cookie`・`Authorization` は第 1 版では渡しません。
- `HEAD` と `GET` 以外のリダイレクト（301・302・303）は、`POST` を `GET`（ボディなし）に替えて追います。307・308 はメソッドとボディを保ちます。

## 5. 応答

```
HTTP/1.0 200 OK
Content-Type: text/html; charset=utf-8
Content-Length: 1256
Content-Location: https://example.org/index.html

<!doctype html>...
```

- 状態行は `HTTP/1.0 CODE REASON` です。CODE は相手のサーバーの値（リダイレクトを追った後の最終のもの）か、ブリッジ自身のエラー（§6）です。
- 頭は CR LF で書きます。ブリッジが返すヘッダーは次のとおりです。

| ヘッダー | 内容 |
|---|---|
| `Content-Type` | 相手の値。`text/*` は charset を `utf-8` に替える |
| `Content-Length` | ブリッジが返す本文の byte 数。`HEAD` には本文がなく、相手の値（変換前）を入れる |
| `Content-Location` | 最終の URL（リダイレクトがなくても必ず付ける）。相対 URL の基準に使う |
| `Content-Language`・`Last-Modified`・`ETag` | 相手が返したときだけ |
| `Location` | 追わなかったリダイレクト（`Location` が URL として不正など）のときだけ |
| `X-Bridge-Truncated` | `1`: 本文が `--max-body` を超えたので、そこまでで切った |
| `Connection` | `close` |

- 本文は、圧縮と chunked を展開した後の byte 列です。`text/*` は次の順で文字コードを決めて UTF-8 に変換します: `Content-Type` の charset → 本文の先頭 2 KiB にある `<meta charset=...>` または `<meta http-equiv="Content-Type" content="...charset=...">` → UTF-8 として正しければ UTF-8 → `windows-1252`。名前は Python の codec 名（`shift_jis`、`euc-jp`、`iso-2022-jp`、`gbk` など）に合わせます。知らない名前は無視します。変換できない byte は U+FFFD にします。
- `text/*` 以外（画像など）は byte 列のまま返します。

## 6. ブリッジ自身のエラー

エラーは `text/plain; charset=utf-8` の短い本文つきの応答です。

| CODE | 場合 |
|---|---|
| 400 | 要求が不正（メソッド・URL・ヘッダー・`Content-Length`） |
| 403 | `--allow` で許していない宛先（リダイレクト先を含む） |
| 413 | 要求のボディが大きすぎる |
| 502 | 接続先への接続の失敗、TLS の失敗、不正な応答、リダイレクトが 5 回を超えた |
| 504 | 接続先が `--timeout` 秒以内に応答しなかった |

## 7. 許可と安全

- 接続してよい宛先は、起動時の `--allow PATTERN`（複数可）で指定します。PATTERN は `HOST`、`HOST:PORT`、`*` を含むワイルドカードで、TCP ブリッジと同じ書式です。PORT を省いた PATTERN は、どのポートにも合います。`--allow-any` はすべてを許可します。何も指定しなければ、どこにも接続しません（すべて 403）。
- 名前の照合は URL に書かれた HOST の文字列で行います（解決後の IP ではありません）。リダイレクトの追跡では、そのたびに照合します。
- `https://` の証明書は、ブリッジを動かすホストの信頼ストアで検証します。検証に失敗したら 502 です（理由は本文に出る）。信頼ストアに加えて、`certifi` が入っていればそのバンドルと、`--cafile` で指定した PEM を信頼します。検証を切る設定は持ちません。
- 同時接続数は `--max-sessions`（既定 8）までです。
- 本文の大きさは `--max-body`（既定 1 MiB）までで、超えた分は捨てます（`X-Bridge-Truncated`）。ゲストの RAM を超える応答を作らせないための上限です。
- CNET セグメントの参加者は誰でもブリッジに要求できます。マルチキャストで LAN に開いたセグメントにブリッジを置くときは、`--allow` を必要な宛先だけに絞ってください。

## 8. Foundation のクライアント

`/bin/http.wax` は、ブリッジを使う最小のクライアントです。

```
http [-b ADDR[:SOCK]] [-i] [-I] [-d DATA] URL
```

- `-b` はブリッジの CNET アドレス（既定 `.FF04:80`）。
- `-i` は応答の頭も出力し、`-I` は `HEAD` を送って頭だけを出力します。`-d DATA` は `POST` します。
- 応答の本文を標準出力へ書きます。状態が 4xx・5xx のときは終了コード 1 です。

WWW ブラウザは、同じ要求と応答を `foundation/lib/http`（`libhttp.h`。`http` コマンドのソースを共有するソースライブラリ。WAL ではなく、l3p を import するプログラムにリンクする）の `http_begin`／`http_head`／`http_read`／`http_end` から使います。
