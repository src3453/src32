# Foundation の C 開発環境（cc・asm・disasm・SDK）

Foundation 上で C とアセンブリのプログラムを作るための道具の契約です。

| 場所 | 内容 |
| --- | --- |
| `/bin/cc.wax` | C コンパイラ。[chibicc](https://github.com/rui314/chibicc)（MIT）に SRC32 のコード生成とリンカを加えたもの（`tools/chibicc`） |
| `/bin/asm.wax` | アセンブラ（`tools/solc-rs` の Rust 版。出力は `tools/asm/asm.py` と同じ） |
| `/bin/disasm.wax` | 逆アセンブラ（`foundation/bin/disasm.c`） |
| `/usr/sdk` | セルフホスト用 SDK。`include/`、`lib/`、`examples/`、`README.md`、`LICENSES.txt` |

`/os` は仮想ディレクトリでファイルを置けないため、SDK はシステムイメージの `/usr/sdk` に置きます。

## 1. cc

```
cc [-E|-S] [-o OUTPUT] [-I DIR] [-D NAME[=VALUE]] [-U NAME] [-include FILE] FILE...
```

- `FILE` は `.c` か、`cc -S` が作った形式の `.a` です。`OUTPUT` の既定は `a.wax` です。
- `-S` は 1 つの `.c` を `.a` に（既定は拡張子を `.a` に替えた名前）、`-E` は前処理の結果を出します。
- 複数の `.c` は、ファイルごとに `/bin/cc.wax -S` を起動して翻訳します。リンク後のアセンブリを `OUTPUT.link.a` に書き、`/bin/asm.wax` で `.wax` にします。一時ファイルは削除します。
- `/usr/sdk/include` はユーザーの `-I` の後に探します。ライブラリは `/usr/sdk/lib` です。

### 1.1 言語

chibicc の C11 サブセットを ILP32・big-endian にしたものです。`int`、`long`、ポインタは 32 bit、`long long` と `double` は 64 bit です。`long double` は `double` です。

次は使えません: `_Atomic` とスレッド、`_Thread_local`、インラインアセンブリ、`-fcommon`（複数の翻訳単位で同じ大域変数を初期値なしで定義すると重複定義の誤り）。整列の指定は、大域変数では 4 byte、局所変数では 8 byte が上限です。

浮動小数点の演算は Berkeley SoftFloat（BSD-3-Clause、`tools/llvm-src32/runtime/softfloat`）を呼びます。

### 1.2 呼び出し規約

[WAX v3 §6](spec_WAX_v3.md) のスタック渡しに従います。引数は SP からの連続するワード（64 bit は上位ワードが先）、引数領域は 8 byte の倍数、可変長引数は型の整列に合わせます。戻り値は R1（64 bit は R1 が下位、R2 が上位）です。R1〜R27 と R31 は呼び出し側が保存します。公開 ABI と違い、構造体は値渡しでき（引数領域へ複写）、構造体を返す関数は結果のアドレスを隠れた第 1 引数で受けます。

### 1.3 リンクと出力形式

`/usr/sdk/lib/index` は 1 行に 1 ユニット（`unit.a symbol...`）です。リンカは `crt0.a` と、未定義の `_` で始まるシンボルを定義するユニットを取り込みます。未定義と重複定義は誤りです。

各ユニットの `; @data` の行より前がコード、後がデータです。出力は PROTECTED の [WAX v2](spec_WAX.md) です。

| 範囲 | 内容 |
| --- | --- |
| `0x00800000`〜 | コード（R X）。入口は先頭の `crt0` |
| `0x00980000`〜 | データ（R W）。`.bss` もファイルに 0 として含む |
| `0x00C00000` から下へ 256 KiB | スタック |

コードは書き込めません。ライブラリの WAL は import せず、libfnd も静的にリンクします。システムコールは `lib/syscall.a` の表を通ります。

### 1.4 libc

`stdio.h`（`scanf` と seek はなし）、`stdlib.h`、`string.h`、`ctype.h`、`assert.h`、`errno.h`、`time.h`、`limits.h`、`sys/types.h`、`sys/stat.h` を libfnd の上に実装しています（`foundation/lib/cc`）。`stdout` は改行で、ファイルは 4 KiB のバッファが満ちたときと `fclose` で書き出します。`<foundation/fnd.h>` などの Foundation のヘッダーも使えます。

## 2. asm

[spec_CPU.md §7](spec_CPU.md) の構文です。`cc` の出力に使うため、`.ZERO n` と `label+N`／`label-N` を受け付けます。`/bin/asm.wax` は大きい入力を扱うため、サイズクラス式のアロケータを持ちます（libfnd の first-fit では行数の二乗の時間がかかる）。

Rust ツールチェーンがない環境では `foundation/boot/build.py` は `asm.wax` を省き、その旨を表示します。`cc` はそのイメージでは `.wax` を作れません。

## 3. disasm

```
disasm [-a] [-r] [-b BASE] [-o OUTPUT] FILE
```

- WAX v2 は `.PROTECTED`／`.PERM`／`.ORG` を付けて出力し、そのままアセンブルできます。WAX v4 は読むための出力です（圧縮セグメントは非対応）。
- `-r` はファイル全体を `BASE`（`-b`、既定 0。`-b` は `-r` を含む）に置いた命令列として読みます。
- `-a` はアドレスを付けます。
- 正規の符号化でない命令は `.DB` で、ファイル外への分岐先は `R!n` で出力します。

## 4. ビルド

`foundation/boot/build.py` の `--commands` に `cc`、`asm`、`disasm` があり、省略するとすべて含みます。`--platform tang-console` の既定は `cc` と `asm` を含みません。`cc` を含むイメージの既定のディスクは 16 MiB（32768 block）です。

`cc` と SDK だけを作るには:

```sh
python foundation/lib/cc/build.py OUT --wal target/foundation-boot/root/lib/fnd.1.wal
```

ホストで SRC32 の C をベアメタルのイメージにする `tools/chibicc/cc.py` も同じコンパイラを使います（コンパイラの検査用）。

## 5. 性能の目安

ゲスト内の翻訳は遅く、`printf` を使う小さなプログラムの `cc` 一回に、testbench の `--cpu cached` で数千 frame（60 Hz 換算で 1〜2 分）かかります。時間の多くは、リンクした約 400 KB のアセンブリのアセンブルです。
