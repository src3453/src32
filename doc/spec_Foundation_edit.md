# Foundation のスクリーンエディタ `edit` と TUI ライブラリ `tcon`

`/bin/edit` は micro 風のキー操作のスクリーンエディタです。画面は curses 風の差分描画ライブラリ **tcon**（terminal controller）で出します。console の仕様は [API §8](spec_Foundation_API.md)、tcon の API は [`<foundation/libtcon.h>`](../foundation/include/foundation/libtcon.h) が正です。

## 1. 起動

```
edit [file...]
```

- ファイルごとにタブを開きます（最大16）。引数がなければ無題の空バッファです。
- 存在しないパスは、その名前の新しいバッファです（保存するまで作りません）。
- ディレクトリ、4 MiB を超えるファイルは開けません。1つも開けなければエラーを表示して終了し、一部だけ失敗した場合は開けたものを編集してメッセージ行に理由を出します。
- STDIN／STDOUT のリダイレクトは使いません。CONSOLE の役割を使います。

## 2. 画面

上から、タブ行、本文（行数 − 3）、状態行、メッセージ行です。変更のあるバッファはタブ名に `*`、状態行に `[+]` が付きます。状態行は行・全行数・表示桁、言語、改行コード（60桁未満では行と桁だけ）です。本文の左は行番号、ファイル末尾より下は `~` です。折り返しはせず、横にスクロールします。

## 3. キー

| キー | 動作 |
|---|---|
| Ctrl+S / Alt+S | 保存 / 名前を付けて保存 |
| Ctrl+O / Ctrl+T | ファイルを開く / 新しいタブ |
| Ctrl+Q | タブを閉じる（変更があれば確認）。最後のタブなら終了 |
| Alt+, / Alt+.、Ctrl+PageUp / PageDown | 前 / 次のタブ |
| 矢印、Home、End、PageUp、PageDown | 移動。Home は最初の非空白と行頭を交互に |
| Ctrl+←→、Ctrl+Home / End | 単語単位、ファイルの先頭 / 末尾 |
| Shift+移動、Ctrl+A、Esc | 選択、全選択、選択解除 |
| Ctrl+C / X / V | コピー / 切り取り / 貼り付け。選択がなければコピーと切り取りは現在の行 |
| Ctrl+K / Ctrl+D | 行の切り取り / 行の複製 |
| Alt+↑↓ | 現在の行を上下へ移動 |
| Ctrl+Z / Ctrl+Y | Undo / Redo |
| Tab / Shift+Tab | インデント / 解除（複数行の選択にも） |
| Enter | 改行し、直前の行の字下げを引き継ぐ |
| Backspace / Delete（Ctrl 併用で単語） | 削除 |
| Ctrl+F、Ctrl+N / Ctrl+P | 検索、次 / 前 |
| Ctrl+R | 置換（ファイル全体を先頭から。`y`／`n`／`a`、Esc で中止） |
| Ctrl+L | 行番号へ移動 |
| Ctrl+W / Ctrl+G | 再描画 / ヘルプ |

- クリップボードはエディタ内だけのもので、タブ間で共有します。
- 検索は行をまたぎません。検索語に大文字がなければ ASCII の大文字と小文字を区別しません。
- 入力欄は末尾への入力と Backspace だけです（Ctrl+U で消去、Ctrl+V で貼り付け）。Esc、Ctrl+C、Ctrl+Q で取り消します。
- Ctrl+C はコピーです。エディタはコンソールを `FND_CON_RAW_NOBREAK` にするので、シェルの中断（[シェル仕様 §9.3](spec_Foundation_shell.md)）は効きません。
- シリアル端末では、端末が送る範囲のキーだけが使えます（Ctrl+H は Backspace、Ctrl+I は Tab と同じ）。貼り付けにも自動字下げがかかります。

## 4. テキストとファイル

- ファイルは byte 列のまま保持します。UTF-8 として不正な byte も、編集しなければそのまま保存します。
- 改行は、すべての LF の前に CR があれば CRLF、それ以外は LF として扱います（混在ファイルの CR は文字として残ります）。BOM と末尾の改行の有無は保ちます。新しいファイルには末尾の改行を付けます。
- タブは4桁ごとの位置まで表示します。字下げは、先頭200行が空白で始まっていれば空白4、そうでなければタブです。
- 全角文字は2桁です。字形が表示されるのは 8×16 表示（`mode 8x16`）だけで、他の表示では `?` になります（編集と保存には影響しません）。入力はシリアル端末の UTF-8 からできます（IME はありません）。
- 保存は上書き（`TRUNC`）と `fnd_sync` です。失敗した場合、ファイルは不完全になりえますが、バッファは残るので保存し直すか別名で保存できます。
- Undo はバッファごとで、入力は単語単位にまとめます。記録が約2万件か1 MiB を超えると古い半分を捨てます。

## 5. 色分け

拡張子で選びます：C 系（`c h cc cpp hpp rs`）、`sol`、シェル（`sh fsh`）、Python、アセンブリ（`a s asm`）、YAML、Markdown。行ごとの簡易な字句解析で、行をまたぐのは C のブロックコメント、Python の三重引用符、Markdown のコードブロックだけです。8192 byte を超える行は色分けしません。

## 6. tcon（WAL `tcon` 1.0、`/lib/tcon.1.wal`）

`fnd` を import する WAL です。プログラムは `--import-wal root/lib/tcon.1.wal` を付けます。

- `tcon_open` はコンソールの大きさと表示モードを読み、`FND_CON_RAW_NOBREAK` にして画面を消します。`tcon_close` は画面を消して色とカーソルを戻し、`LINE` にします。開いている間の表示モードの変更は想定しません。
- `tcon_put`／`tcon_print`／`tcon_fill` は裏バッファに書くだけです。`tcon_refresh` が表バッファと比べ、違うセルだけを ANSI で送ります。キー入力は libfnd の `fnd_con_getkey`／`fnd_con_pollkey` を使います。
- `tcon_scroll(t, top, bottom, lines, attr)` は `CSI n M`／`CSI n L` で行を動かし、両方のバッファも同じように動かします。呼び出し側は入ってきた行と、変わった部分だけを描けば足ります。
- 右下の1セルは、書くと画面がスクロールするため文字を表示できません（背景色だけ `CSI K` で塗ります）。
- 全角の範囲は console の字形集合（JIS X 0208 と U+FFFD）です。8×16 以外では、そのうち U+3000–U+9FFF と全角英数記号だけを2桁にします。
- 画面を他の出力が壊した場合は `tcon_invalidate` で次の更新を全面描画にします。

## 7. 検証

```
python -m unittest discover -s foundation/tests/edit
python -m unittest discover -s foundation/tests/console
```

Clang と `src32_testbench` が必要です。
