# Foundation Uxn / Varvara

`uxn ROM.rom [args...]` は Uxn（Uxntal）仮想マシンと Varvara デバイスの外部コマンドです。
ROM は Foundation のパスで指定し、シェルから起動します。
CPU は 64 KiB のアドレス空間、256 byte の device page、256 byte の working stack と
return stack を持ちます。短い値は big-endian で積みます。

## 起動と終了

```
uxn /hello.rom
uxn /game.rom arg1 arg2
```

- ROM の先頭は `0x0100` に読み込み、リセットベクタ `0x0100` を評価します。
- ROM は最大 `0x0fff00` byte（bank 0 の `0x100` 以降と bank 1〜15）。
- ROM の後ろの引数は Varvara の Console 引数として渡します。
- `Console/vector` が設定されていれば、各引数の byte を `type=2`（argument）、
  引数の区切りを `type=3`（argument-spacer）、最後を `type=4`（end）で通知します。
- `System/state` に 0 以外を書くと、そのベクタの終了時に停止します。
  終了コードは `state & 0x7f` で、`0x80` は成功（0）です。
- Esc はエミュレータを終了します。Uxn プログラムには Esc を渡しません。
- 画面を一度も使わないプログラムは `/dev/sgc` と `/dev/fb0` を開きません。

## CPU

- 8-bit opcode。下位 5 bit が命令、`0x20` が short、`0x40` が return、`0x80` が keep。
- `BRK`/`JCI`/`JMI`/`JSI`/`LIT`/`LIT2`/`LITr`/`LIT2r` は mode bit を含めた `0x00` 系の特別な命令です。
- stack pointer は 8-bit で、あふれ・不足時は 256 で wrap します。
- 相対ジャンプの byte は符号付き、short は絶対アドレスです。
- `DIV` は 0 除算で 0 を返します。`SFT` のシフト量は常に 1 byte です。
- `LDA`/`STA` は bank 0 の 16-bit アドレスだけを扱います。
- 実行が `BRK` に達するまで 1 ベクタを評価します。停止条件は `System/state` のみです。

## デバイス

| device | 実装 |
|---|---|
| System (0x00) | `expansion` の fill/cpyl/cpyr、`wst`/`rst`、`r`/`g`/`b`、`debug`、`state`。`metadata` は無視 |
| Console (0x10) | `vector`、`read`、`type`、`write`、`error`、`debug1/2`。キーボード入力を `type=1` で通知 |
| Screen (0x20) | 320×240、2 layer、`auto`/`x`/`y`/`addr`/`pixel`/`sprite`。60 Hz で vector |
| Audio (0x30/0x40/0x50/0x60) | 4ch の sample/ADSR/pitch/volume/position/VU。SGU の stereo DAC で 44100 Hz に混合 |
| Controller (0x80) | `vector`、`button`、`key`、`player` |
| File (0xa0/0xb0) | `name`/`length`/`read`/`write`/`stat`/`delete`/`append`。作業ディレクトリはプロセスの cwd |
| Datetime (0xc0) | `year`/`month`/`day`/`hour`/`minute`/`second`/`dotw`/`doty`/`isdst`。RTC 秒を UTC として分解 |
| Mouse (0x90) | vector を保持するが、Foundation にポインタ入力がないためイベントは発生しない |

`System/expansion` は 16 bank をサポートします。bank 0 は Uxn の 64 KiB 空間そのもので、
bank 1〜15 は CPU からは見えない追加メモリです。`cpyl` と `cpyr` は同じ前方コピーです。

### Screen

SGC の 320×240 の 1 plane に、Varvara の背景・前景 2 layer の合成結果を描きます。
`System/r`,`g`,`b` の 3 short（各 4 bit × 4 色）から CLUT の 0〜3 を作り、
layer の値を色番号に変換して、前回の表示から変化した横方向の連続区間だけを
`SET_COLOR` + `RECT` で送ります。

- 座標は符号付き 16-bit。範囲外は SGC と同様にクリップします。
- `Screen/width` と `Screen/height` の読み出しは常に 320/240 を返します。書き込みは無視します。
- `auto` は参照実装の bit 割り当てと増分をそのまま使います。
- `sprite` は 1-bit/2-bit、flip、layer、blend の 16 通り、`auto` の length/address 増分に対応します。

### Console と Controller

- キーボードの文字は Console の `read`/`type=1` と Controller の `key` の両方へ渡します。
  両方の vector を設定した場合、同じキーで両方のイベントが発生します。
- Controller の button は USB HID の物理キーで、A=左Ctrl、B=左Alt、Select=左Shift、
  Start=Home、方向キー=矢印です。`key` は文字キーを 1 byte として渡し、vector の後に 0 に戻します。
- Esc はエミュレータ終了に使い、矢印キーと修飾キーは Console の文字としては渡しません。

### File

`File/name` に NUL 終端のパスを書くと、それまで開いていたファイルまたはディレクトリを閉じます。
`length` は後続の read/write/stat のバイト数です。`read`/`write` は同じ stream 位置から続けます。

- ディレクトリの `read` は `dddd\tname\n`（ディレクトリは `name/`）を返します。
  `dddd` は 4 桁の 16 進サイズ、大きすぎるファイルは `?`、ディレクトリは `----`、失敗は `!!!!` です。
- `stat` は `length` 桁の詳細を書き、`success` にその桁数を返します。
- `write` は `append=0` で切り詰め、`append=1` で末尾へ追加します。成功時は書けた byte 数を返します。
- `delete` は成功で `success=1`、失敗で 0 です。
- パスは fnd のファイル API を通るため、Foundation のマウントと権限に従います。

### Audio

Audio の sample は bank 0 の 8-bit unsigned mono、`length` は sample 数です。
`pitch` を書くと、そのチャンネルの `addr`/`length`/`adsr`/`volume` を使って再生を開始します。
ADSR は 15 分の 1 秒単位、`pitch` の bit 7 は one-shot、それ以外は loop です。
4 チャンネルを 16-bit stereo に混合し、SGU の DAC へ FIFO に空きがある分だけ投入します。
ノートが終わると `Audio/vector` を評価します。`output` は現在の envelope の VU、
`position` は sample の現在位置です。

## 制限

- Mouse の移動・ボタン・スクロールは発生しません。
- Console の `addr`/`mode`/`exec`（0x1c〜0x1f）による子プロセス実行は未対応です。
- Screen の任意サイズ変更は未対応で、常に 320×240 です。
- `System/metadata` は読み飛ばし、`System/debug` の screenshot は行いません。
- Uxn の実行は協調的です。`BRK` を返さない無限ループはコマンドを占有します。

## ビルドと起動

`foundation/boot/build.py` / `foundation/run.py` の通常ビルドに `/bin/uxn.wax` が含まれます。
`uxn` は `libsgc` を import するため、モジュールを絞る場合は `--libs sgc` が必要です。

```powershell
python foundation/run.py --commands uxn --libs sgc
```

シェルで `uxn /hello.rom` を実行します。ROM は `--root` や `--bin-dir` でディスクへ入れられます。

## 検証

```powershell
cargo build --release --bin src32_testbench
python -m unittest discover -s foundation/tests/uxn -v
$env:FND_MM='nommu'
python -m unittest discover -s foundation/tests/uxn -v
Remove-Item Env:FND_MM
```

`foundation/tests/uxn/core.c` は WAX と同じ `foundation/bin/uxn_core.h` をホストで実行し、
全 opcode の mode、stack の wrap、メモリ、分岐、DEI/DEO を検査します。
`test_guest.py` はシェルから ROM を起動し、Console 出力、SGC の画素、Controller のキー、
File の書き込みを確認します。

## 参照

- [Uxntal](https://wiki.xxiivv.com/site/uxntal.html)
- [Uxntal reference](https://wiki.xxiivv.com/site/uxntal_reference.html)
- [Varvara](https://wiki.xxiivv.com/site/varvara.html)
- [uxn11 reference implementation](https://wiki.xxiivv.com/etc/uxn11.c.txt)
