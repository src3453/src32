# SLINK のエミュレータ実装（カーネル・slinkd・入力と時刻）

仕様は `doc/spec_SLINK.md`。FPGA の UART RTL、BIOS の切り替え、MONITOR チャネルは未実装。Tang 実機では未実行。

- UART はカーネル（`kernel/slink.c`）が持つ。受信は IRQ3 で、PeC 入力と共有しエッジで保持されるので、W1C してから両方を読み切る。
- IRQ3 は最初のタイマー tick で有効にする。起動中のカーネルは IE=1 なので、`fnd_kernel_run` で有効にすると、待っていた UART の 1 byte でカーネル内トラップ（panic cause=3）になる。`slinkd --slink` で起動中に切り替えると再現する。
- testbench の `--uart-tcp` は 60 fps に合わせるが、遅れを取り戻さない。取り戻すと待機中にゲスト時間だけが一気に進み、リンク断（5 秒）と誤判定して互換モードへ落ちる。症状はホストの `the board sent unframed text` と、端末に混じる `^C` などのごみ。
- console の共通キューは 256 件で、シェルは `CON_READ_KEY` で 1 件ずつ取る。満杯のまま線を読むと 257 文字目以降が消えるので、満杯の間は読まない（50 tick 取り出しがなければ再開して Ctrl+C を通す）。
- `slinkfsd` は init より前の同梱モジュールなので、init と shell の pid が 1 ずれる（`ps`／`top`／ディスク起動のテスト）。
- Git Bash の heredoc で Python 編集スクリプトを書くと `\` が `\` になる。バイト列の定数を含む編集はファイルを直接書くこと。

検証:

```
python -m unittest discover -s tools/slink -v
python -m unittest discover -s foundation/tests/slink -v
```
