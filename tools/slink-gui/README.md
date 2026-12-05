# SLINK GUI

[SLINK](../../doc/spec_SLINK.md) のブラウザ画面です。サーバー（FastAPI）が `slinkd` を内蔵するので、`slinkd` を別に起動する必要はありません。

| 画面 | 内容 |
|---|---|
| 上のランプ | 回線（UART）とチャネルごとの通信。緑は RX（ボード→ホスト）、オレンジは TX（ホスト→ボード）。互換モードでは UART だけが光る。薄い表示は今の接続が運ばないチャネル。マウスを重ねると累計（UART は byte、他はフレーム） |
| 左の欄 | `slinkd` の起動・再起動・停止、ポート、CNET、時刻、SLINK への切り替え、接続状態 |
| 端末 | console（互換モードでは生の UART） |
| AUX | `/dev/uart0`。接続すると SLINK モードに切り替わる |
| ファイル | 一覧、アップロード（ドロップ可）、保存、フォルダ作成、名前変更、削除。1 ファイル 16 MiB まで |
| 入力 | キーボード、マウス、ゲームパッド（Gamepad API の standard 配列） |
| ログ | ボードの LOG、`slinkd`、GUI |

## 準備

Python 3.11 以上と Node.js が必要です。リポジトリのルートで実行します。

```powershell
python -m venv tools/slink-gui/.venv
```

```powershell
tools/slink-gui/.venv/Scripts/python -m pip install -r tools/slink-gui/requirements.txt
```

```powershell
npm --prefix tools/slink-gui/web install
```

```powershell
npm --prefix tools/slink-gui/web run build
```

## 起動

```powershell
tools/slink-gui/.venv/Scripts/python tools/slink-gui/server.py
```

ブラウザが開きます。ポートに `COM5` やエミュレータの `tcp:127.0.0.1:5700` を入れて「起動」を押します。`--port` を付けると起動と同時に接続し、`--no-browser` でブラウザを開きません。GUI の待ち受けは `--http`（既定 8760）です。サーバーを Ctrl+C で止めると `slinkd` も止まり、ボードは互換モードに戻ります。

- COM ポートを開くプログラムは 1 つだけです。CLI の `slinkd.py` を動かしたままでは起動できません。
- 起動中は `slinkd` の公開ポート（5760〜5763）とトークン（`~/.cpt32/slinkd.token`）が使えるので、`slinkfs.py` などは併用できます。ファイルと入力は同時に 1 接続です。
- 画面の URL には起動ごとのトークンが付きます。サーバーが表示した URL を開いてください。`127.0.0.1` 以外には公開しません。
- 端末は接続した後の出力だけを表示します。

## 開発

`server.py --dev --no-browser` と `npm --prefix tools/slink-gui/web run dev` を並べて起動し、サーバーが表示する `Vite dev:` の URL を開きます。

| ファイル | 内容 |
|---|---|
| `manager.py` | 内蔵する `slinkd.Daemon` の起動・停止・状態・ログ |
| `bridge.py` | ファイル操作と、ブラウザの入力から PERIPH への変換 |
| `server.py` | HTTP・WebSocket の API と画面の配信 |
| `web/` | Vite の画面 |

## テスト

`tools/slink` の Python 製の偽ボードに対して実行します。依存がないと skip になります。

```powershell
tools/slink-gui/.venv/Scripts/python -m unittest discover -s tools/slink-gui -v
```
