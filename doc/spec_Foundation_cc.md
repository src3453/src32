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
cc [-E|-S|-c] [-o OUTPUT] [--no-fpu] [-I DIR] [-D NAME[=VALUE]] [-U NAME] [-include FILE] FILE...
```

- `FILE` は `.c`、`cc -S` が作った形式の `.a`、`asm` が作ったオブジェクト `.o` のいずれかです。`OUTPUT` の既定は `a.wax` です。
- `-c` は 1 つの `.c` をオブジェクト `.o`（§2.1）に、`-S` はアセンブリ `.a` にします（既定は拡張子を替えた名前）。`-E` は前処理の結果を出します。
- `.c` はアセンブリを経由せず、`cc` がオブジェクトを直接書きます（複数なら、ファイルごとに `/bin/cc.wax -c` を起動します）。`.a` は `/bin/asm.wax` でオブジェクトにします。できたオブジェクトは、`cc` 自身がライブラリのオブジェクトとリンクして `.wax` を書きます。
- `-c` のオブジェクトは、`-S` の出力を `asm` でオブジェクトにしたものと byte 単位で一致します。
- 一時ファイル（`OUTPUT.N.o`）は `OUTPUT` の隣に作り、削除します（`/tmp` は小さい RAM ディスクのため使いません）。リンクに失敗したときは `OUTPUT` を作りません。
- `/usr/sdk/include` はユーザーの `-I` の後に探します。ライブラリは `/usr/sdk/lib` です。

### 1.1 言語

chibicc の C11 サブセットを ILP32・big-endian にしたものです。`int`、`long`、ポインタは 32 bit、`long long` と `double` は 64 bit です。`long double` は `double` です。

次は使えません: `_Atomic` とスレッド、`_Thread_local`、インラインアセンブリ（`-S` はそのまま出力し、オブジェクトを書くときは誤りにします）、`-fcommon`（複数の翻訳単位で同じ大域変数を初期値なしで定義すると重複定義の誤り）。整列の指定は、大域変数では 4 byte、局所変数では 8 byte が上限です。

`float` の四則、比較、32 bit 以下の整数との変換は Extension F 命令（[spec_CPU.md](spec_CPU.md) §4.7）になり、`__SRC32_FPU__` が定義されます。`double` と 64 bit 整数との変換は Berkeley SoftFloat（BSD-3-Clause、`tools/llvm-src32/runtime/softfloat`）を呼びます。`--no-fpu` を付けると `float` も SoftFloat になります（呼出規約は同じ）。`/usr/sdk` のライブラリは F 命令を含まないように `--no-fpu` でビルドします。

### 1.2 呼び出し規約

[WAX v3 §6](spec_WAX_v3.md) のスタック渡しに従います。引数は SP からの連続するワード（64 bit は上位ワードが先）、引数領域は 8 byte の倍数、可変長引数は型の整列に合わせます。戻り値は R1（64 bit は R1 が下位、R2 が上位）です。R1〜R27 と R31 は呼び出し側が保存します。公開 ABI と違い、構造体は値渡しでき（引数領域へ複写）、構造体を返す関数は結果のアドレスを隠れた第 1 引数で受けます。

### 1.3 リンクと出力形式

`/usr/sdk/lib` は事前にアセンブルしたオブジェクトです。`index` は 1 行に 1 ユニット（`unit.o symbol...`）です。リンカは入力のオブジェクト、`crt0.o`、未定義の `_` で始まるシンボルを定義するユニットを取り込みます。未定義と重複定義は誤りです。

各オブジェクトのコードとデータ（§2.1）を分けて並べ、再配置して、PROTECTED の [WAX v2](spec_WAX.md) を書きます。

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

Rust ツールチェーンがない環境では `foundation/boot/build.py` は `asm.wax` を省き、その旨を表示します。`cc` はそのイメージでも `.c` と `.o` から `.wax` を作れますが、`.a` は扱えません。

### 2.1 オブジェクト（`.o`）

出力名が `.o` のとき、`asm`（`asm.py` と Rust 版）は再配置できるオブジェクトを書き、何も表示しません。`cc` も `.c` から同じ形式を直接書きます（`tools/chibicc/emit.c`）。

- 行全体が `; @data` の行（`cc` の出力が持つ印）より前がコード、後がデータです。どちらも 4 byte の倍数に詰めます。
- `.ORG`、`.PERM`、`.PROTECTED` は使えません。
- ラベル（`label±N` も）を絶対値で使えるのは `LDIH`、`LDIL`、`.DWORD` だけです。分岐先に使うのは相対値なのでそのままです。
- そこで定義していない `_` で始まる名前は、他のオブジェクトのシンボルです。`LDIH`、`LDIL`、`.DWORD`、分岐先に使えます。分岐は遠い分岐と同じ中継コード（R14 を壊す）になります。
- `_` で始まるラベルを公開します。

形式は big-endian の 32 bit 値で、次の順です。

| 部分 | 内容 |
| --- | --- |
| ヘッダー（28 byte） | `S32O`、コードの byte 数、データの byte 数、定義の数、外部シンボルの数、再配置の数、名前表の byte 数 |
| 本体 | コード、データ |
| 定義（各 8 byte） | 名前表内の位置、コード先頭からの位置。名前順 |
| 外部シンボル（各 4 byte） | 名前表内の位置。最初に参照した順 |
| 再配置（各 16 byte） | 書き換える位置、`種類 \| (外部シンボル番号+1) << 8`（このオブジェクト内なら 0）、このオブジェクト内の参照先の位置、加算値 |
| 名前表 | NUL 終端の名前 |

種類は 1 が上位 16 bit（`LDIH`）、2 が下位 16 bit（`LDIL`）、3 が 32 bit（`.DWORD`）です。位置はコード先頭からで、コードの byte 数以上はデータ内を指します。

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

testbench の `--cpu cached` で、`printf` を使う小さなプログラムの `cc` 一回は約 550 frame（60 Hz 換算で約 9 秒）です。大半はリンクで、約 200 KB の `.wax` の読み書きです。大きいプログラムでは翻訳の時間が行数に応じて増えます（約 500 行で約 250 frame、`.wax` まで約 730 frame）。`cc -c` で一度 `.o` にしたファイルは、次から `.o` を渡せばその分がかかりません。
