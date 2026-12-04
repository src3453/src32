# SLINK のホストツール

[SLINK](../../doc/spec_SLINK.md) は、1 本の UART で端末、ログ、CNET、ファイル転送、ホストの入力機器と時刻を運びます。

| ファイル | 内容 |
|---|---|
| `slink.py` | 符号化、リンク層、モードの切り替え（I/O なし） |
| `slinkd.py` | シリアル線を開く常駐プログラム |
| `slinkfs.py` | `slinkd` を通じてボードのファイルを読み書きする |
| `slinkinput.py` | キーボード、マウス、ゲームパッドを `slinkd` を通じてボードへ送る |

実機のシリアルポートには `pyserial` が必要です。**エミュレータと Tang Console の実機** で動きます（実機は `--port COM7` のように指定します）。BIOS は未対応なので、SLINK で接続したままボードをリセットしないでください。

## エミュレータで使う

Foundation を UART を TCP に公開して起動し、`slinkd` を接続します。

```powershell
python foundation/boot/build.py build/foundation
```

```powershell
cargo run --release --bin cpt32 -- build/foundation/foundation.wax --uart-tcp 127.0.0.1:5700
```

```powershell
python tools/slink/slinkd.py --port tcp:127.0.0.1:5700 --slink --interactive
```

別の端末から:

```powershell
python tools/slink/slinkfs.py ls /
```

`slinkd` を `--slink` なしで始めると互換モード（生の UART）のままで、CNET の指定やファイル・AUX の接続があると SLINK モードに切り替えます。

CNET を使うには、UDP セグメントの相手を指定します（拡張カードの CNET を使わない構成で起動してください）。

```powershell
python tools/slink/slinkd.py --port tcp:127.0.0.1:5700 --peer 127.0.0.1:32041 --bind 127.0.0.1:32032 --net 1
```

## キーボード・マウス・ゲームパッド・時刻

`slinkd` の接続後に、別の端末で次を実行します。開いたウィンドウに向けたキーとマウス操作、接続したゲームパッド（Windows の XInput のみ）がボードの `/dev/input` へ届きます。

```powershell
python tools/slink/slinkinput.py
```

`slinkd` は接続のたびにホストの時刻を送り、ボードの RTC を合わせます。止めるときは `--no-time` を付けます。

公開するポート（端末 5760、AUX 5761、ファイル 5762、入力 5763）は 127.0.0.1 だけです。ファイルと入力のポートは起動ごとのトークン（`~/.cpt32/slinkd.token`）を要求します。

## GUI

[`tools/slink-gui`](../slink-gui/README.md) は `slinkd` を内蔵し、起動と設定、端末、AUX、ファイル、入力、ログをブラウザの画面で扱います。

## テスト

```powershell
python -m unittest discover -s tools/slink -v
```
