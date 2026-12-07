# CNET HTTP ブリッジ

CPT32 の CNET セグメント上に 1 ノードとして参加し、Foundation の `http` コマンドや WWW ブラウザの代わりに HTTP／HTTPS の要求を出すホストプログラムです。TLS の暗号化・復号と証明書の検証、リダイレクト、gzip／chunked の展開、文字コードの UTF-8 への変換はブリッジが行い、CNET 側は平文の HTTP/1.0（L3P のストリーム、ソケット 80）です。プロトコルと安全上の約束は [doc/spec_NET_http.md](../../doc/spec_NET_http.md) にあります。

## 使い方

エミュレータの `config.yaml` で CNET カードを UDP セグメントにつなぎ、ブリッジのポートを `peers` に入れます（[tools/cnet-bridge](../cnet-bridge/README.md) と同じ。TCP ブリッジとは別のポートにします）。

```yaml
network_segment:
  - name: lan
    network: 1
    udp:
      bind: "127.0.0.1:32032"
      peers: ["127.0.0.1:32041"]   # HTTP ブリッジ
```

接続してよい宛先を `--allow` で必ず指定します（指定がなければすべて 403）。

```powershell
python tools/http-bridge/http_bridge.py --bind 127.0.0.1:32041 --peer 127.0.0.1:32032 --net 1 --allow "*.example.org" --allow example.com:443
```

Foundation のシェルから:

```
/> http https://example.org/
/> http -i http://example.org/
/> http -b 0001.FF04 -d name=value http://example.org/form
```

| オプション | 意味 |
|---|---|
| `--bind HOST:PORT` / `--multicast` / `--peer` / `--segment-id` / `--net` | セグメントの指定（TCP ブリッジと同じ） |
| `--node N` | ブリッジのノード番号（既定 `FF04`） |
| `--allow PATTERN` | 接続を許す宛先。`HOST`、`HOST:PORT`、ワイルドカード（複数可）。リダイレクト先にも適用 |
| `--allow-any` | すべての宛先を許す |
| `--max-sessions N` | 同時接続数（既定 8） |
| `--max-body BYTES` | 返す本文の最大（既定 1 MiB）。超えた分は切り、`X-Bridge-Truncated: 1` を付ける |
| `--timeout SEC` | 接続先を待つ時間（既定 15） |

## テスト

```powershell
python -m unittest discover -s tools/http-bridge -v
python -m unittest discover -s foundation/tests/http -v
```

前者は Python の代役クライアントでブリッジを確かめます（ローカルの `http.server` が相手）。後者は testbench 上の Foundation の `http` コマンドからブリッジ経由で取得します（testbench・Clang・Cargo の wasm32 ターゲットが必要）。
