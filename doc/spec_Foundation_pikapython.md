# Foundation PikaPython

Foundation の `/bin/pika.wax` と `/lib/pika.1.wal` は、PikaPython 1.14 を
WAL 上で動かすインタプリタとライブラリです。PikaPython 本体は
`foundation/lib/pika/vendor/pikapython/` に MIT のまま収録し、
Foundation 向けの HAL・libc・ビルドだけを `foundation/lib/pika/` に置きます。

## 使い方

```text
pika                  # REPL。プロンプトは >>>。exit() で終了する
pika script.py        # cwd を基準にファイルを読み、実行して終了する
pika /dd/0/script.py  # 絶対パスも使える
```

REPL とスクリプトはシェルから継承した STDIN/STDOUT と fs セッションを使います。
REPL では `print(42)` のように式を入力でき、`exit()` でシェルへ戻ります。
`pika script.py` は実行後にシェルへ戻り、エラー時は `pika: path: <status>` を
STDERR へ出して負の値を返します。

使える主な機能は、整数・真偽値・文字列・`list`・`dict`・`tuple`・`range`・
`len`・`print`・`for`/`while`/`if`・関数・クラス・`open`/`read`/`write` です。
`PIKA_EXEC_ENABLE=0` のため `exec()` は使えません。スレッド・イベント・
タイマ・ホスト側の補完履歴も無効です。

## ビルド

`foundation/boot/build.py` は `pika` を標準コマンドに含め、必要な
`/lib/pika.1.wal` を自動で作ります。個別に作る場合は次を使います。

```powershell
python foundation/boot/build.py OUT --stop-ticks 1000 --commands pika --libs pika
python foundation/lib/pika/build.py OUT_DIR --fnd OUT_DIR/lib/fnd.1.wal
```

`foundation/lib/pika/build.py` は `api/__pikaBinding.c` を
`gen_binding.py` で WAL 用の動的バインディングへ変換し、PikaPython の
コア・`PikaStdLib`・Foundation の HAL と一緒に `libpika.wal` へリンクします。
生成物の `pika_binding.c` はビルド先だけに置き、リポジトリへは入れません。

## WAL API

`foundation/include/foundation/libpika.h` と `foundation/lib/pika/pika.exports` が
ABI 1.0 の契約です。WAL を import するゲストは `fnd_init` 後に使います。

| 関数 | 内容 |
| --- | --- |
| `pika_init()` / `pika_deinit()` | インタプリタのルートを作る／破棄する |
| `pika_run(source)` | ソース文字列を実行する |
| `pika_run_file(path)` | 継承した fs セッションでファイルを読んで実行する |
| `pika_shell()` | 継承したコンソールで REPL を実行する。終了時に line mode を戻す |
| `pika_last_error()` | 直前の失敗の負の値。成功後は 0 |
| `pika_version(out, cap)` | `"1.14.0"` を書く |

コマンド `/bin/pika.wax` はこの API を呼ぶだけの薄い WAX です。WAL を
直接使うゲストは `--import-wal /lib/pika.1.wal` でリンクします。

## 移植時の契約

### HAL と libc

- `pika_platform.c` は上流の `PikaPlatform.c` を Foundation 向けに複製した
  フォークです。SRC32 に弱いシンボルが無いため `PIKA_WEAK` を空にし、
  上流の弱い既定実装は `pika_hal.c` の明示的な関数で置き換えます。
- `pika_platform_malloc` は `fnd_mem_alloc` の先頭に 8 バイトのサイズ
  ヘッダを付け、8 バイト境界のポインタを返します。ペイロードは 0 で
  初期化します。PikaPython は初期化していないバッファを C 文字列として
  読む箇所があり、ホストの新しいページが 0 であることに依存しています。
- `pika_platform_printf` / `snprintf` / `vsnprintf` と `FILE` は
  `pika_libc.c`・`pika_hal.c` にあります。浮動小数点は `PIKA_FLOAT_TYPE_DOUBLE=0`
  の binary32 で、ツールチェーンの SoftFloat を使います。

### ビッグエンディアン

- `PikaObj.c` の `fast_itoa` は上流の 2 桁テーブルがリトルエンディアン
  前提です。SRC32 では数字を直接書き出す実装へ置き換えています。
- `fast_atoi` の数値テーブルは値そのものなので変更していません。

VM に埋め込まれた bytecode（`PIKA_PYTHON` の下の `uint8_t` 配列）は、上流では
リトルエンディアンです。添字、`len`、`for`、`in`、`max`／`min`、`join`、`dict.update`
などがこの配列を実行するので、サイズ（u32）と定数の番号（u16）をビッグエンディアンに
書き換えて収録しています。上流を更新したら
`python foundation/lib/pika/bytecode_endian.py` を実行します（`--check` は検査だけで、
`foundation/tests/pika` が実行します）。

### ネイティブの引数なしメソッド

`obj_runMethodArg0` は、ネイティブの引数なしメソッド（`__del__`、`__str__`、
`__repr__` など）を `pika_runFunction0_ex` のバイトコード経由で呼ばず、
`methodArg_getPtr` で直接呼びます。このバイトコード経路は SRC32 上で
`args_getBuff` の不正ポインタに落ちるためです。バイトコードの
`def __del__` などは従来どおり VM 経由です。直接呼び出しでも
`@rt` の戻り値は同じように取り出し、メソッド引数は呼び出し側の契約どおり
解放します。

### 設定

`foundation/lib/pika/pika_config.h` で次を固定しています。

- `PIKA_SYNTAX_LEVEL_MAXIMAL`、`PIKA_ARG_NUM_MAX=16`、`PIKA_LINE_BUFF_SIZE=256`
- `PIKA_FILEIO_ENABLE=1`、`PIKA_FLOAT_TYPE_DOUBLE=0`
- `PIKA_SHELL_FILTER_ENABLE=0`、`PIKA_SHELL_HISTORY_ENABLE=0`、`PIKA_TAB_ENABLE=0`
- `PIKA_EVENT_ENABLE=0`、`PIKA_EXEC_ENABLE=0`、`PIKA_POOL_ENABLE=0`
- `PIKA_ASSERT_ENABLE=0`、`PIKA_METHOD_CACHE_ENABLE=0`、`PIKA_ARG_CACHE_ENABLE=0`
- `PIKA_STRING_UTF8_ENABLE=0`、`PIKA_STD_DEVICE_UNIX_TIME_ENABLE=0`

WAL のデータブロックはコードアドレスを保持できないため、`api/` の生成表に
あるメソッドの関数ポインタは `gen_binding.py` が実行時に組み立てる
`pika_bind` 呼び出しへ変換しています。PikaPython のバージョンを上げるときは
`api/` を上流のコンパイラで作り直し、この変換とポートの契約を再確認します。

## 検証

```powershell
python -m unittest foundation.tests.pika.test_pika -v
```

このテストは既定の起動ディスクをビルドし、`/pika_test.py` を書いて
`pika /pika_test.py` と REPL（`pika` → `print(9)` → `exit()`）を
`src32_testbench` の PCG 画面で確認します。個別の手動確認は次のとおりです。

```powershell
python foundation/boot/build.py OUT --stop-ticks 1000 --commands pika --libs pika
# 起動ディスク OUT/foundation.img に fs2 で /t.py を書き、
# OUT/foundation.wax を src32_testbench で実行する
```

`pika` コマンドのスタックは 128 KiB（`foundation/boot/build.py`）です。
PikaPython のパーサと VM はコマンド既定の 16 KiB より深く再帰するためです。

## 制限

- **既知の不具合（#213）**: リスト内包表記（`[x * 2 for x in range(4)]`）は、変数を参照できず
  `NameError`／`UnboundLocalError` になります。
- **既知の不具合（#211）**: 組み込み関数の呼び出しとオブジェクトの生成が非常に遅く、1 回で
  百万サイクル以上かかります（[CGE §14.1](spec_CGE.md)）。
- `exec()` とホストの PikaCompiler は無効です。ソースからのコンパイルは
  起動時に WAL 内のパーサで行いますが、実行時 `exec` は提供しません。
- `PIKA_EVENT_ENABLE=0` のためイベント・スレッド・タイマ API はありません。
- シェルの補完辞書は WAL のデータブロックに置けないため無効です。履歴と
  Tab 補完も同様です。
- メモリは Foundation の heap を共有します。大きなリストやネストした
  スクリプトは `free` の残量に注意してください。
