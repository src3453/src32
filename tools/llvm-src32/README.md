# LLVM → SRC32 freestanding C / C++ toolchain

`csc` と独立した、C / C++ / LLVM IR → SRC32 ASM → WAX コンパイラ。
`tools/csc` は非推奨 (deprecated) です。今後更新しません。C guest の新規開発にはこの LLVM/SRC32 ツールチェーンを使用してください。
CPT32 の RAM 上で起動し、引数なしの `int main(void)` を呼び、戻り値を R1 に残して HALT します。入口は `uint32_t` 引数を 2 つまで受け取れます（例：`int main(uint32_t r1, uint32_t r2)`）。その場合、起動時点の R1 と R2 がそのまま引数になります（ローダからの引き渡し用。Foundation の stage1 → カーネルで使用）。

`<cpt32/cpu.h>` の `cpt32_halt()` はSRC32の`HALT`命令を出力するintrinsicです。引数・戻り値はなく、有効なIRQが受理されると呼出し直後から再開します。この関数名は予約済みで、ユーザー定義しないでください。inline assembly全般が使えるわけではなく、引き続き拒否されます（出力のない空のテンプレート、つまりコンパイラバリアだけは受け付けてコードを出しません）。
拡張P（特権レベルとSYSCALL）用のintrinsicとSYSCALLハンドラーは下の「Extension P」を参照してください。

CMake 用モジュールは `cmake/SRC32.cmake`。

## 必要なツール

- Python 3.11 以降、`python -m pip install -r tools/llvm-src32/requirements.txt`
- Clang（検証済み: ROCm 同梱 Clang 20）。`--clang PATH`、環境変数 `CLANG`、PATH の順に選択。Windows では ROCm の標準インストール先も探索。
- CMake 3.20 以降と Ninja（CMake ビルド時）。Ninja がない場合は `python -m pip install ninja`。
- 実行検証用: `cargo build --bin src32_testbench`。Windows では `.exe` を使う。拡張子なしの古い Linux バイナリと混同しないこと。

Clang は MIPS の 32-bit big-endian 設定で LLVM IR のみを生成し、機械語生成は SRC32 バックエンドが行います。MIPS 機械語バックエンドを含まない ROCm Clang も利用できます。`-G0` は内部の `-mips-ssection-threshold` オプションが未対応エラーになるため渡しません。

Python と llvmlite は同じ環境へインストールしてください。複数 Python がある場合、CMake の `SRC32_PYTHON_EXECUTABLE` を明示します。
llvmlite は LLVM 自身による IR のパース・検証・モジュールリンク・データレイアウト計算に使用します。

## コンパイルキャッシュ

ccache をインストールして、ビルドを起動するシェルで `SRC32_CLANG_LAUNCHER` を設定すると、C/C++ から LLVM IR へのコンパイル結果を再利用できます。この設定は `driver.py` の直接実行、CMake、Foundation のビルドで共通です。

PowerShell の例

```powershell
$env:SRC32_CLANG_LAUNCHER = "ccache"
python foundation/boot/build.py target/foundation-boot
ccache -s
```

Bash では `export SRC32_CLANG_LAUNCHER=ccache` を使います。設定値には PATH 上の実行ファイル名か実行ファイルのフルパスを指定します。キャッシュの保存先を指定する場合は `CCACHE_DIR` を設定します。

キャッシュは翻訳単位ごとに利用します。LLVM IR のリンク、SRC32 コード生成、WAX/WAL やディスクイメージの組み立ては毎回実行されます。設定を解除すると Clang を直接起動します。

## CMake

リポジトリルートから、付属の4翻訳単位の検証プロジェクトをビルド:

```sh
cmake -S tools/llvm-src32/examples/conformance -B build/src32-c -G Ninja -DSRC32_PYTHON_EXECUTABLE=/path/to/python -DSRC32_CLANG=/path/to/clang -DSRC32_OPTIMIZATION=1
cmake --build build/src32-c --target conformance
```

生成物は `build/src32-c/conformance.wax`。パスに空白があっても引数は分離して渡されます。
Ninja が PATH にない場合は `-DCMAKE_MAKE_PROGRAM=/path/to/ninja` も指定します。

自分のプロジェクト:

```cmake
cmake_minimum_required(VERSION 3.20)
project(my_cpt32_program LANGUAGES NONE)
include("/path/to/src32/tools/llvm-src32/cmake/SRC32.cmake")

src32_add_library(game_logic
    SOURCES src/game.c src/math.c
    INCLUDE_DIRECTORIES include
    DEFINITIONS SCREEN_WIDTH=320)

src32_add_executable(game
    SOURCES src/main.c
    LIBRARIES game_logic
    OPTIMIZATION 1
    ORIGIN 0
    STACK_TOP 0x100000
    ENTRY main)
```

- `src32_add_library` は再利用可能な **ソースライブラリ**。ネイティブ `.a/.lib` アーカイブではありません。`LIBRARIES` で依存するソースライブラリも指定可能。重複ソースは一度だけコンパイル。
- include ディレクトリ・define は利用側も含めて共有。ターゲットごとの private コンパイル設定や既存のネイティブライブラリを混在させる機能はありません。
- `src32_add_executable` は `<target>.wax` を生成する CMake カスタムターゲット。`SRC32_IMAGE` ターゲットプロパティから出力パスを取得可能。
- Clang の依存ファイルから、実際に読み込んだヘッダー変更を追跡。コンパイラ本体・ランタイム・アセンブラ変更でも再ビルド。
- `LANGUAGES NONE` は意図的です。ホスト用 C コンパイラの検出・リンクを行いません。このモジュールは標準 `add_executable()` の置換や既存 CMake プロジェクトの無変更移植用 toolchain file ではありません。
- 対応ジェネレータの検証対象は Ninja。各ターゲットは全翻訳単位をまとめてリンクするため、変更時にその実行ファイル全体を再コンパイルします。

## CLI

```sh
python tools/llvm-src32/driver.py main.c helper.c -I include -DLEVEL=3 -O1 -o game.wax
python tools/llvm-src32/driver.py main.c helper.c -S -o game.a
python tools/llvm-src32/driver.py main.c helper.c --emit-llvm -o game.ll
python tools/llvm-src32/driver.py game.ll -o game.wax
```

入力は `.c`、`.cpp`、`.cc`、`.cxx`、`.ll`、`.bc` の組合せ。C は C11、C++ は C++17 としてコンパイルします。`-O0`（既定）、`-O1`、`-O2` は C/C++ 入力に適用。IR 入力を再最適化する指定ではありません。
`--origin`、`--stack-top`、`--entry` で配置・起動関数を指定。
`-j N`／`--jobs N`（既定は CPU 数）は複数入力・Newlib・SoftFloat の Clang 呼び出しを並列化します。パース／リンクは入力順のままなので、出力は `-j` に依存しません。
`--save-temps DIR` は各入力の IR、リンク済み `linked.ll`、`output.a` を保存。
`--depfile PATH` は出力生成成功後に Make 形式の依存ルールを書き出します。
`.bin` 出力は raw バイト列で配置・エントリ情報を持ちません。非ゼロ origin では WAX を使ってください（ROM image のように読み込む側が配置を知っている場合を除く）。
`--data-origin ADDR`（CMake `DATA_ORIGIN`）は ROM 用配置です。LLVM の `constant`（`const` 修飾の文字列・表など）はコードの後ろに残し、書込み可能な静的データは RAM の `ADDR`（8-byte 整列）に置きます。初期値を持つ変数を先に並べ、その初期値イメージを定数の後ろへ格納し、起動コードが `main` より前に word 単位でコピーし、続くゼロ初期化領域を 0 で埋めます。出力イメージに RAM 側の block は含まれません。`--protected` とは併用できず、起動時 SP が書込み可能データ領域に入る配置は拒否します。利用例は [C 版 BIOS](../../bios/README.md)。

## Extension P（特権レベルと SYSCALL）

[拡張P](../../doc/spec_CPU_priv.md) のための intrinsic を `<cpt32/cpu.h>` で宣言しています。すべて呼出し位置へ直接展開され、同名の関数は定義できません。

| intrinsic | 展開 | 制約 |
|---|---|---|
| `cpt32_syscall(number, context, a1, a2, a3, a4)` | a1〜a4 を R1〜R4 に置き `SYSCALL number, context`、R1 を返す | number・context は0〜255の整数定数。U/Sどちらでも使用可。`CPT32_SYSCALL0..4` マクロあり |
| `cpt32_mfsr(sr)` / `cpt32_mtsr(sr, value)` | `MFSR` / `MTSR` | sr は `CPT32_SR_*` の定数。Sモードのみ |
| `cpt32_cpu_features()` | `CPUID` | `CPU_FEATURES`（R2）を返す。`CPT32_FEATURE_P`、`CPT32_FEATURE_V` で調べる。`CPUID` の R1/R2 はパイプライン CPU が後続命令へ forward するので NOP は不要。Extension V の SR（`CPT32_SR_VCTL`、`PTBR`、`VFAULT`、`TLBFLUSH`、`TLBINV`）も `cpt32_mfsr`/`cpt32_mtsr` で使える |
| `cpt32_run_user(entry, user_stack_top)` | カーネルの SP/FP/再開PC/STATUS を保存し、`USP`・`EPC`・`STATUS.PU` を設定して `IRET` | Sモードのみ。ユーザーのIEはカーネルと同じ。保護領域は事前に設定。再入不可 |
| `cpt32_return_to_kernel(code)` | 保存したカーネル状態へ `IRET` し、`cpt32_run_user` が code を返す | SYSCALLハンドラーから呼ぶ。戻らない |
| `cpt32_halt()` | `HALT` | Sモードのみ |
| `cpt32_jump(entry, r1, sp)` | R1=r1、R28(SP)=sp、R29(FP)=0 を設定して `JR entry` | 戻らない。モード・IEは変えない。ブートローダーの引き渡し用 |
| `cpt32_ctx_resume(frame)` | `cpt32_ctx_current = frame`、trap depth = 0 にしてトラップスタブの復元経路へ分岐 | `kernel_trap` が必要。Sモードのみ。戻らない。最初のコンテキストの開始用 |

`void syscall_dispatch(cpt32_trap_frame *frame)` を定義すると、`main` の前に SYSCALL スロット（`0xFFFF000C`）に `JR R30` を置き、S の R30 に入口を入れます。`irqc_dispatch` も定義したときは、CAUSE で振り分ける共通の入口になります。
入口は S のスタック（Uからの呼出しでもバンク切替えでカーネルの R28）に136 byteを確保し、`frame->r[0]` に CAUSE、`frame->r[n]` に Rn（`r[28]` は未使用で0）を保存して呼び出します。
戻ると `frame` から R1〜R31 を復元して `IRET` するので、`frame->r[1]` に書いた値が `cpt32_syscall` の戻り値になります。
番号は `CPT32_CAUSE_SYSCALL_NUMBER(frame->r[0])`、コンテキストは `CPT32_CAUSE_SYSCALL_CONTEXT(...)` で取り出します。

サンプル: [`examples/syscall-user-c`](../../examples/syscall-user-c/README.md)（カーネルとユーザープログラムを1つの WAX にまとめたもの）。

#### 文脈切替トラップスタブ（`kernel_trap`）

`cpt32_ctx_frame *kernel_trap(cpt32_ctx_frame *frame)` と `void kernel_panic(uint32_t cause, uint32_t epc)` を定義すると、起動コードは IRQ slot 0〜15 と例外 slot `0xFFFF0004`/`08`/`0C` のすべてに `JR R30`（S バンクの R30 = スタブ）を置き、IRQC ENABLE を 0 にします。契約は [Foundation 仕様 §3](../../doc/spec_Foundation.md) です。

- トラップ時、スタブは全レジスタ・CAUSE・EPC・STATUS を `*cpt32_ctx_current`（34 語の `cpt32_ctx_frame`）へ保存します。U からなら `r[28..30]` は `USP`/`UFP`/`UGP`、S（idle など）からなら現在の R28〜R30 です。
- R28 を `--stack-top`（カーネルスタック頂上）、R29 を 0 にして、割込み禁止のまま `kernel_trap(frame)` を呼びます。戻り値の frame を `cpt32_ctx_current` にし、EPC、STATUS（PIE/PU/PSM のみ）、R1〜R31 を復元して `IRET` します。S frame へ戻るときは R28/R29 を frame から読み、R30 はスタブのアドレスのまま保ちます。
- 保護領域には触れません。別プロセスの frame を返す前に、カーネルが `cpt32_mtsr` で書き換えてください。
- `cpt32_trap_depth` は 1 から始まり、カーネル実行中は 1 です。この間のトラップ（`cpt32_ctx_resume` 前の SYSCALL やカーネル内の例外）は frame を書き換えず、`kernel_panic(cause, epc)` を呼びます。
- `cpt32_ctx_current` と `cpt32_trap_depth` はスタブが用意するので、C では `<cpt32/cpu.h>` の extern 宣言で参照します（定義するとエラー）。`irqc_dispatch`/`syscall_dispatch`/`--protected` とは併用できません。
- `cpt32_ctx_resume` 後、`main` のスタックは捨てられます（スタブは毎回 `--stack-top` から使います）。
- S モードのコードは R30 を変えてはいけません（このバックエンドは R30 を使いません）。

サンプル: [`examples/kernel-trap-c`](../../examples/kernel-trap-c/README.md)（協調切替、S モード idle からの脱出、タイマープリエンプション）。

### `--protected`（ユーザーモード実行ファイル）

```sh
python tools/llvm-src32/driver.py app.c --protected --origin 0x100000 --stack-top 0x200000 --user-stack-size 0x4000 -o app.wax
```

- 出力は [保護付き WAX](../../doc/spec_WAX.md)。コード block は R/X、データ（静的データとゼロ初期化領域）block は R/W、ユーザースタックは `--stack-top` の下 `--user-stack-size` byte（既定 0x4000、8の倍数）です。
- `--page-align` はデータ block の先頭を 4 KiB 境界にそろえます（`--protected`／`--wax3`／`--wal` 用）。コードのページとデータのページが分かれるので、ページ単位で権限を付ける Foundation の仮想記憶（Extension V）で W^X になります。WAX v3 ではデータ block の整列も 4096 になります。
- WAX v3（`--wax3`／`--wal`）では、ゼロ初期化の書換可能な大域変数をデータの末尾に並べ、ファイルには block の最後の非ゼロ語（または再配置語）までだけを書きます。残りは `memory_size` で表し、ローダがゼロ埋めします。Foundation は起動のたびにファイル全体を読むため、ゼロの配列をファイルに含めないでください。
- 起動コードは HALT できないので、`main` の戻り値を R1 に置いて `SYSCALL 0` を発行します。**`SYSCALL 0` を exit とするのはこのツールチェーンの規約**で、読み込む BIOS/OS が定義します（Foundation では 0 番は `sys_info` で、終了は `proc_exit` です。[Foundation §12](../../doc/spec_Foundation.md)）。
- `cpt32_halt`、`cpt32_mfsr`、`cpt32_mtsr`、`cpt32_run_user`、`cpt32_return_to_kernel`、`cpt32_ctx_resume`、`irqc_dispatch`、`syscall_dispatch`、`kernel_trap` はSモード専用なのでエラーです。デバイスは BIOS/OS が SYSCALL で提供します。
- 現在、保護付き WAX を起動できるのは BIOS の WAX loader（未実装）だけです。ホストの直接ロードは拒否します。
- CMake では `src32_add_executable(... PROTECTED USER_STACK_SIZE 0x4000)`。

### WAX v3 / WAL

[WAX/WAL v3](../../doc/spec_WAX_v3.md) の実行ファイルとライブラリを、[call ABI 1](../../doc/spec_WAX_v3.md#6-public-call-abi-1-src32-module-stack-abi)（引数はスタック、R30 = モジュールの origin）で作ります。読み込むのは Foundation カーネルです（[Foundation §9.5](../../doc/spec_Foundation.md)）。

```sh
# ライブラリ（WAL）。位置独立で、--origin は指定しない
python tools/llvm-src32/driver.py lib.c --wal --image-id my.lib --abi-version 1.2 --exports lib.exports -o lib.wal
# それを使う実行ファイル（WAX v3）。固定アドレス
python tools/llvm-src32/driver.py app.c --wax3 --import-wal lib.wal --origin 0x800000 --stack-top 0xC00000 -o app.wax
```

- `--pie` は WAX v3 を[再配置可能な実行形式](../../doc/spec_WAX_v3.md)（§3.1、nommu Linux の FLAT 形式に相当）にします。`--origin`／`--stack-top` は指定しません（内部の固定アドレス `0x100000` にリンクし、スタックはその直下）。ドライバーは `0x01000000` ずらした 2 回目のリンクと突き合わせて、アドレスを持つデータ語と `LDIH`／`LDIL` の組を見つけ、relocation table に書きます。突き合わせで説明のつかない差やアドレスの半端な使い方（例：アドレスの加算や切り捨て）はエラーです。Foundation のカーネルはこの画像を空いている場所に読み込み、再配置して起動します。`--heap-hint BYTES` は、プログラムが求めるヒープの大きさです（既定は OS の 128 KiB）。
- `--exports FILE` は WAL が公開する記号の一覧です。1 行に 1 つ、関数は名前と [§6](../../doc/spec_WAX_v3.md) の signature（例：`fnd_write fn(u32,ptr,u32,ptr)->i32`）、オブジェクトは `名前 object` と書きます。`#` 以降と空行は無視します。一覧にない関数は外から見えません。
- signature の型は C の型と対応していなければなりません。`u32`/`i32` は 32-bit 整数、`u64`/`i64` は 64-bit 整数、`ptr` はポインタ、戻り値の `void` です（符号は LLVM IR に残らないので、`u32` と `i32` の区別は一覧の記述に従います）。`char`、`short`、`bool`、`float`、`double` の引数や戻り値、構造体の値渡し、可変長引数は境界を越えられないのでエラーです（浮動小数点はビット列を `u32`／`u64` で渡します）。`fnptr`（関数記述子）はまだ対応していません。
- `--import-wal WAL`（複数可）を指定すると、定義のない関数とグローバル変数のうち、その WAL が export しているものを import にします。使わなかった WAL は依存表に入りません。依存の `min_minor` は指定した WAL の `abi_minor` です。C 側は普通に `extern` で宣言して呼びます。
- import した関数の呼び出しは、記述子（8 bytes、RW データの末尾に置く）の 2 語を読み、呼び出し側の R30 をフレームに保存して、R30 を提供側の origin にしてから `JALR` し、戻ったら R30 を戻します。import した関数のアドレスを取ることはできません（記述子は値でなければならないため）。import したオブジェクトは、記述子の 1 語目のアドレスで読み書きします。
- WAL のコードは位置独立です。アドレスはすべて「オフセット + R30」で作り、分岐は相対か R30 から計算します。**WAL の静的データにアドレスを入れることはできません**（v3 にはロード時の再配置がないため。例：`static int *p = &x;`、文字列へのポインタの表、関数ポインタの表）。そうした初期値はエラーになるので、実行時に計算してください。コード中の文字列定数や関数のアドレスは使えます。
- ブロックはコード（RX）とデータ（RW、静的データと import 記述子）の 2 つです。WAL にはスタックと入口がなく、起動コードも入りません。
- `--wax3` の起動コードは `main` の戻り値を R1 に置いて Foundation の `proc_exit`（`SYSCALL 0x11`）を呼びます。`--os` は今のところ `foundation`（OS ABI 1.0）だけです。
- `--image-id` の既定は出力ファイル名（小文字）、`--abi-version` の既定は `1.0` です。WAX では `abi_major` はアプリケーションの契約の版です。
- 実例：[`foundation/tests/wal`](../../foundation/tests/wal)（WAL から WAL を import する例）、libfnd の WAL 化（`foundation/boot/build.py` がシェルと `/bin` のコマンドをそれを import する WAX v3 にする。export 一覧は `foundation/lib/fnd/fnd.exports`）。

### WAX v4 / WAL v4

[WAX/WAL v4](../../doc/spec_WAX_v4.md) を [call ABI 2](../../doc/spec_WAX_v4.md#11-call-abi-2) で作ります。Foundation の標準の形式です。すべて位置独立で、`--origin`、`--stack-top`、`--pie`、`--page-align` は指定しません。

```sh
python tools/llvm-src32/driver.py lib.c --wal4 --image-id my.lib --abi-version 1.2 --exports lib.exports -o lib.wal
python tools/llvm-src32/driver.py app.c --wax4 --import-wal lib.wal -o app.wax
```

- `--user-stack-size`、`--heap-hint`、`--image-id`、`--abi-version`、`--exports`、`--import-wal`、`--os` は v3 と同じ意味です。
- `--compress none|rle|lzma`（既定 `none`）は TEXT と DATA を conde の形式で圧縮します。小さくならないセグメントは非圧縮のままです。
- `--app-name`、`--app-version` は METADATA に入ります。
- `--import-wal` に指定できるのは v4 の WAL だけです。
- v3 の制限のうち次はなくなります：WAL の静的データにアドレスを置けます。関数ポインタ（記述子のアドレス）はモジュールを越えて渡せ、import した関数のアドレスも取れます。signature に `i8`、`u8`、`i16`、`u16`、`f32`、`f64`、`fnptr` と可変長（`...`）が使えます。構造体の値渡しは引き続きできません。
- `extern_weak`（`__attribute__((weak))` を付けた宣言）は weak import になります。weak な定義は扱えないので、属性は利用側の宣言だけに付けます。
- C++ の静的初期化子と `__attribute__((constructor))`／`destructor` は INIT／FINI になります。
- コンパイル時には `__SRC32_CALL_ABI__` が 2 になります。インラインアセンブリやコードのアドレスを OS に渡すコードは、call ABI 2 の約束（R30 は DATA の配置先、関数ポインタは記述子のアドレス）に合わせてください。

## Rust

`no_std` の Rust クレートは `cargo_src32.py` でビルドします。Cargo で `core`（と `alloc`）を rust-src からビルドし、fat LTO 後の LLVM IR（[`rust/src32-none.json`](rust/src32-none.json) のターゲット、C と同じデータレイアウト）を globaldce で整理してから `driver.py` に渡します。`-o` などそれ以外のオプションは `driver.py` へそのまま渡ります。

```sh
python tools/llvm-src32/cargo_src32.py --manifest-path game/Cargo.toml -o game.wax
python tools/llvm-src32/cargo_src32.py --manifest-path cmd/Cargo.toml --build-std core,alloc \
    --foundation-wal target/foundation-boot/root/lib/fnd.1.wal -o hello.wax
```

rustc の LLVM メジャー版は llvmlite と一致している必要があり、stable の Rust は `RUSTC_BOOTSTRAP=1` で起動します。ベアメタル用の [`cpt32`](../../sdk/rust/cpt32/)、Foundation 用の [`fnd`](../../sdk/rust/fnd/) クレートと使い方・制約は [Rust ガイド](../../sdk/rust/README.md) にあります。テスト: `test_rust.py`（[`rust/conformance`](rust/conformance/) を opt-level 0/2 で実行。Rust がない環境では skip）と `foundation/tests/rust`。

rustc の IR のために、バックエンドは次も扱います（C からも使えます）: `llvm.{s,u}{add,sub,mul}.with.overflow`（i1〜i32 と i64 の add/sub）、任意の結果幅の `llvm.scmp`/`llvm.ucmp`（i1〜i32、i64 のオペランド）、飽和変換 `llvm.fptosi.sat`/`llvm.fptoui.sat`（NaN は 0、範囲外は端の値。SoftFloat の `__src32_fix*_sat`）、`llvm.trap`（`unreachable` と同じく HALT して停止）、`llvm.is.constant`（常に偽）、`llvm.experimental.noalias.scope.decl`（無視）、出力のない空のインラインアセンブリ（`core::hint::black_box` のバリア。コードなし）、定数の `undef` の配列・構造体（0 で埋める）。

## C++ 開発サンプル

[`examples/hello-cpp`](../../examples/hello-cpp/README.md) はクラスを使う複数翻訳単位と C SDK の混在プロジェクトです。CMake と CLI の両方でビルドできます。
C++ の起動関数は `extern "C" int main()` とし、C SDK ヘッダーも `extern "C"` で囲みます。
ドライバは例外・RTTI・threadsafe statics・cxa atexit を無効にし、コンストラクタ／デストラクタの alias 生成も抑制します。
標準 C++ ライブラリ、new/delete ランタイム、動的グローバル初期化、終了時デストラクタは提供しません。weak/COMDAT を生成するテンプレートや inline メソッド等も現行バックエンドでは利用できません。メソッドを別の `.cpp` に定義する例と詳しい制限はサンプルを参照してください。

## 対応範囲

| 機能 | 契約 |
|---|---|
| C のデータモデル | big-endian、ポインタ/int/long/size_t は32 bit、char は8 bit signed、short は16 bit、long long は64 bit |
| 整数 | LLVM i1–i32 と i64、符号付き／符号なし算術・比較・除算・剰余・シフト・型変換 |
| メモリ | グローバル、ゼロ初期化、文字列、配列、構造体、packed 構造体、GEP、グローバル／関数ポインタの再配置 |
| 関数 | 複数翻訳単位、同名 static の分離、再帰、直接／間接呼出、構造体引数と戻り値 |
| 制御フロー | 分岐、ループ、switch、select、並列コピーによる phi |
| スタック | 固定／動的 alloca、VLA、stacksave/stackrestore。最大アラインメント8 byte |
| ランタイム | memcpy、memmove、memset、memcmp、strlen。未解決のものだけ同梱実装をリンク。ユーザー実装を優先 |
| 可変長引数 | `<stdarg.h>`（`va_list`/`va_start`/`va_arg`/`va_copy`/`va_end`）と可変長関数の直接・間接呼出。Clang の MIPS o32 規約（`va_list` は `char *`）に従い、`va_arg` は Clang がインライン展開し、バックエンドは `llvm.va_start`/`va_copy`/`va_end` と `llvm.ptrmask` を実装。可変部の引数は型のアラインメント（最大8 byte）に揃えて積む。`printf` 系のようなユーザー実装の整形関数や `vprintf` へ `va_list` を渡す呼出に使える（`printf` 自体は付属しない） |
| 浮動小数点 | `float`/`double` を IEEE-754 のビット列として整数と同じスロット・引数 word・戻り値で運ぶ（double は上位 word が先）。算術・比較・変換・`fneg`/`fabs`/`copysign`/`sqrt`/`fma`/`fmuladd` は FPU を使わず、compiler-rt 互換ルーチン（`__addsf3` など）の呼出に変換する。実体は Berkeley SoftFloat（`runtime/softfloat`）で、必要なときだけリンクし、到達できる関数だけを出力 |
| LLVM intrinsic | メモリ操作、整数 min/max/abs/bswap/ctpop/ctlz/cttz、符号なし飽和減算 `llvm.usub.sat`（i1–i32/i64）、`llvm.{s,u}{add,sub,mul}.with.overflow`（i1–i32、i64 は add/sub と umul）、三方向比較 scmp/ucmp（i1–i32/i64、結果は任意幅）、飽和変換 `llvm.fpto{s,u}i.sat`、trap/debugtrap、is.constant、noalias.scope.decl、expect/assume、lifetime/debug 等の対応部分 |

### FPU（既定で有効、`--no-fpu` で無効）

既定では、`float`（binary32）の四則、比較、32 bit 以下の整数との変換（飽和変換を含む）、`__builtin_sqrtf`、`__builtin_fmaf`、`llvm.minnum`/`llvm.maxnum` を Extension F 命令（[`doc/spec_CPU.md`](../../doc/spec_CPU.md) §4.7）にします。Clang には `__SRC32_FPU__` を定義し、`-fno-math-errno` を渡します。`sqrtf()` の呼び出しは、ランタイムの `sqrtf` が `FSQRT` 1 命令になるだけで呼び出し自体は残ります。

- `double`、64 bit 整数との変換、`float` と `double` の変換、`frem` は引き続き SoftFloat です。
- 値の持ち方と呼出規約は変わりません。`--fpu` と `--no-fpu` のコードやライブラリは混ぜてリンクできます。
- Extension F のない CPU では不正命令になるので、そのときは全体（ライブラリを含む）を `--no-fpu` でビルドします。CPU の対応は CPUID の `CPU_FEATURES` bit 6（`CPT32_FEATURE_F`）で確かめられます。
- テストは `test_fpu_*`。同じ IEEE ベクトルを `test_float_instructions_against_ieee_vectors` が `--no-fpu` で実行します。

### 命令スケジューラ（Extension D、`--dispatch-width N`）

`--dispatch-width 2` は基本ブロック内の命令を並べ替え、同じサイクルに発行できる組の前に `DIS`（[`doc/spec_CPU_dispatch.md`](../../doc/spec_CPU_dispatch.md)）を置きます。値は CPU の実行ユニット数で、`dispatch` CPU は 2 です（`DIS n` が CPU の幅を超えると無視されます）。既定は 0（無効）で、出力は従来と変わりません。実装は `sched.py` です。

- 並べ替えはレジスタの依存を保ちます。メモリアクセスは MMIO の可能性があるので互いに順序を変えず、SP の書き換えもまたぎません。分岐はブロックの末尾のままで、`SYSCALL`・`MFSR`・浮動小数点・アトミックなどの命令は区切りになります。
- ロード直後にその値を使わないよう、独立な命令を間に置きます。
- `DIS` は拡張 D のない CPU では 1 サイクルかかる NOP です。`dispatch` 以外（`pipeline` など）で動かすプログラムには付けないでください。
- コードは 7% 前後大きくなります。Foundation 全体を有効にしてビルドすると FNDBOOT の上限 2 MiB を超えます。
- `-O2` の 6 カーネル（`examples/bench-c-rust/c/kernels.c`）では、`dispatch` CPU で無効時の 1.25 倍（幾何平均）でした。
- テストは `test_sched.py`（スケジューラ単体）と `test_toolchain.py` の `test_dispatch_schedule`。

### アトミック（Extension a）

LLVM IR の `load atomic`／`store atomic`／`fence`／`cmpxchg`／`atomicrmw`（C11 の `_Atomic` と `<stdatomic.h>`、`__atomic_*`／`__sync_*`、C++ の `std::atomic` 相当の組み込み、Rust の `core::sync::atomic`）を Extension a の命令（[`doc/spec_CPU.md`](../../doc/spec_CPU.md) §4.9）にします。実装は `atomics.py` です。

| 操作 | 生成する命令 |
| --- | --- |
| load／store | `LD`／`ST` と、メモリオーダーに応じた `FENCE`（§4.9 の表） |
| 32 bit の compare-exchange、exchange、fetch-add、fetch-sub | `CAS`、`ASWAP`、`AADD`（`FENCE` は不要） |
| 8／16 bit の read-modify-write すべて、32 bit のそれ以外（`and`/`or`/`xor`/`nand`/`max`/`min`/`umax`/`umin`/`uinc_wrap`/`udec_wrap`/`usub_cond`/`usub_sat`） | 整列したワードの `CAS` ループ（big-endian のバイト位置） |
| `float` の `fadd`／`fsub`／`fmin`／`fmax` | `CAS` ループ。`--no-fpu` では `fadd`／`fsub` が SoftFloat の呼び出しになり、`fmin`／`fmax` はエラー |
| `syncscope("singlethread")`（`atomic_signal_fence` など） | `FENCE` を出さない |

- 値は 8／16／32 bit（ポインタと `float` を含む）で、自然な境界に整列している必要があります。64 bit は命令がないのでエラーです。Clang が `double`、64 bit、大きい構造体を `__atomic_*` のライブラリ呼び出しにした場合は、未定義シンボルのエラーになります（`libatomic` はありません）。
- 対象は Main RAM だけです。MMIO や VRAM への操作はバスエラーになります。DMA が書き込み中のメモリには使えません。
- `--no-fpu` に相当する無効化オプションはありません。アトミックを使わないプログラムは Extension a の命令を含まず、ない CPU でアトミックを正しく代替する手段（割り込み禁止）はユーザーモードにないためです。CPU の対応は CPUID の `CPU_FEATURES` bit 11（`CPT32_FEATURE_ATOMIC`）で確かめます。エミュレータの CPU はすべて対応しています。
- `tools/chibicc`（Foundation の `cc`）は対応していません。`_Atomic` への代入と読み出しは通常の `ST`／`LD`（`FENCE` なし）、`+=` や `++` はコンパイルエラーで、`<stdatomic.h>` はなく `__STDC_NO_ATOMICS__` を定義します。
- テストは `test_atomic_*` と、Rust の conformance（`test_rust.py`）です。

### 浮動小数点ランタイム

浮動小数点命令または `__addsf3`/`__ltdf2`/`__fixdfdi`/`fmod`/`sqrt`/`fma` 等の未定義宣言があるときだけ、ドライバが `runtime/softfloat` を `-O2` でコンパイルしてリンクします（`-ffp-contract=off` で `fmuladd` を避けますが、IR 入力の `llvm.fmuladd` は乗算→加算の2回丸めで処理します）。
`rt.c` が compiler-rt 互換ルーチン（四則 `__{add,sub,mul,div}{sf3,df3}`、比較 `__{eq,ne,lt,le,gt,ge,unord}{sf2,df2}`、変換 `__extendsfdf2`・`__truncdfsf2`・`__fix[uns]{sf,df}{si,di}`・`__float[un]{si,di}{sf,df}`）と `fmod[f]`/`sqrt[f]`/`fma[f]` を Berkeley SoftFloat 3e（`source/` は無改変、BSD-3-Clause、`UPSTREAM.md` 参照）の上に実装します。丸めは最近接偶数、例外フラグは `softfloat_exceptionFlags` に記録するだけで（トラップなし）、NaN の伝播規則は SoftFloat の `8086` 特化です。
ユーザーのコードが同名の関数を定義していればそちらを優先し（`SRC32_HAVE_<名前>`）、SoftFloat を自前で持つプログラムとは名前が衝突する翻訳単位を省きます。使われない関数・ルーチンはコードに出力しません。
FP 環境（丸めモード変更）、`half`/`bfloat`/`fp128`/`x86_fp80`、ベクトル、`llvm.minnum` 等の未列挙 intrinsic、`math.h` の他の関数は未対応です。
テスト: `fp_vectors.py` がホストの IEEE 演算から作る数千件のビット列ベクトル（`test_float_instructions_against_ieee_vectors`）、言語機能（`test_float_language_features`）、可変長引数（`test_variadic_*`）、WAL 内での利用（`foundation/tests/wal`）。

同梱 string ランタイムはゲストの `-O0`/`-O1`/`-O2` 指定によらず `-O2` で生成します。
`memcpy` は両端の 4 byte 境界が一致するとき、`memset` は先頭を整列させてから、範囲内の 32-bit ワードを処理します。
先頭・末尾の端数と境界が一致しないコピーは byte 単位です。任意の C オブジェクトを扱えるようワード型に `may_alias` を指定し、範囲外のワードアクセスは行いません。
`memmove` は重なりに応じた byte 単位の順方向／逆方向コピーを維持します。ユーザー定義関数の優先と、外部 Newlib ソースのコンパイル方針は従来どおりです。

Clang の `mips-unknown-none` / o32 は **big-endian 32-bit C の IR 生成用**。MIPS 命令は生成しません。
LLVM の `ccc` / `fastcc` と元ターゲット ABI ヒント `inreg` は、直接・間接呼出側と定義側を一貫して SRC32 のスタック渡しへ変換します。Clang が `-O1` / `-O2` で内部関数へ付ける `fastcc` も利用できます。`tail` は通常呼出として扱い、末尾呼出最適化は保証しません。
ホスト用 x86 の `.ll/.bc` を単に SRC32 として読み替えることは禁止し、互換性のない data layout はエラーにします。
複数モジュールをリンクする場合、data layout 文字列は完全一致が必須です。配置へ影響しない差だけの場合も安全優先で拒否します。

### 明示的に非対応

SIMD・ベクトル、`half`/`fp128`、64 bit のアトミック、例外、inline asm（空のバリアを除く）、TLS、alias/ifunc、weak/comdat 等の未対応 linkage、`ccc` / `fastcc` 以外の calling convention、`musttail`、i33–i63/i65以上。
未対応命令・intrinsic・定数は位置情報を含むエラーにし、不正な命令へ置換しません。
LLVM IR 全仕様／C11 全仕様を実装したという意味ではありません。

既定ではstdio、malloc、ファイル、OS API は付属しません。標準ヘッダーも `stddef.h/stdint.h/stdbool.h/stdarg.h/limits.h/string.h` の freestanding 用です。
`--newlib-source PATH`（CMake: `NEWLIB_SOURCE PATH`）を明示すると、別途用意したNewlibのヘッダーとportable Cソースを使用し、文字列・整数・ソート・nano allocatorを利用できます。Newlib本体は同梱・自動取得しません。対応API、ヒープ設定、取得方法、配布上の注意は[外部Newlibサンプル](../../examples/newlib-c/README.md)を参照してください。既定の `portable` プロファイルでは printf/stdio、ファイルI/O、locale、libmなどのNewlib全体は使えません。

`--newlib-profile posix`（`--newlib-cache DIR` でIRのキャッシュ先を指定）は、`argz ctype errno locale misc reent search signal stdio stdlib string time` と `libm` を一度IRにしてキャッシュし、未解決シンボルの索引から必要な翻訳単位だけをリンクします。ライブラリは `-Os`、printfはfull版（`%lld`対応）、scanfはnano版です。OS層（`_open`、`_sbrk`など）は利用側が用意します（Foundationでは pkcl、[doc/spec_pkcl.md](../../doc/spec_pkcl.md) §9）。バックエンドにエイリアスと弱いシンボルがないため、キャッシュするIRでエイリアスは転送関数に、弱いシンボルは強いシンボルに書き換えます。ユーザーコードは `-std=gnu11` でコンパイルされます。`-Os`／`-Oz` も指定できます。
追加の API はCで実装して一緒にリンクするか、同じ ABI を守る SRC32 ランタイムとして用意してください。
外部 C ライブラリの組み込み例は [`Berkeley SoftFloat デモ`](../../examples/softfloat-c/README.md)。Release 3e のソースを同梱し、整数演算で binary32 を実装するライブラリを `-O2` でリンクします（C の `float` 演算そのものはコンパイラが同じ SoftFloat へ変換するので、このデモのようにビット列を直接扱う必要はありません）。
既存 sol / csc の関数呼出 ABI とはバイナリ互換ではありません。

## SRC32 ABI とメモリ配置

- R0 はゼロ、R28 は SP、R29 は FP、R31 は LR。IRQライブラリ使用時はR30がベクタの分岐先用に予約されます。R13〜R27 は 32 bit 以下のスカラー SSA 値の置き場で、このツールチェーンが作る関数どうしでは R13〜R20 が caller-saved（呼出しをまたがない値用）、R21〜R27 が callee-saved（使う関数がフレームに保存し、戻る前に復元）。その他のレジスタは caller-saved。拡張Pでは R28〜R30 がS/Uでバンクされます。
- 公開 call ABI 1 では R1〜R27 が caller-saved なので、import 関数の呼出し、`setjmp`/`longjmp`、`cpt32_run_user`/`cpt32_return_to_kernel`/`cpt32_ctx_resume`/`cpt32_jump` をまたいで生きる値はレジスタに置きません。手書きのアセンブリから C 関数を呼ぶ場合は R21〜R27 が保存されることを当てにでき（R13〜R20 は壊れうる）、C から手書きのアセンブリを呼ぶ場合はそのアセンブリが R21〜R27 を保存する必要があります。
- スタックは下向き、呼出境界は8-byte整列。引数は呼出時 SP から順に4-byte単位で格納。i64・double と aggregate は big-endian の連続 word（`float` は1 word）。可変長関数では、名前付き引数に続く可変部の各引数を型のアラインメント（最大8）に揃える。`va_start` は FP+8+名前付き引数の大きさ（`va_arg` が必要に応じて再整列する）を指す。
- callee は旧 FP、LR を8 byte保存し、その位置を FP とする。第1引数は FP+8。SSA 値・ローカルは FP より下の独立スロット。
- 32-bit戻り値は R1。64-bit戻り値は low=R1、high=R2。8 byte超の aggregate 戻り値は LLVM の sret ポインタを使用。
- 既定 origin=0、stack top=0x100000。コードに続けて整列済み静的データを配置。ゼロ初期化領域も WAX に含む。
- 起動時 SP がイメージ内に入る配置は拒否。ただし再帰／VLAによる実行時スタック枯渇の自動検出はありません。十分な RAM とスタック余白を確保してください。
- 分岐・呼出は絶対アドレスをロードして JR/JALR。大きなコードでも相対16-bit距離へ依存しません。
- 正しさ優先の実装。32 bit 以下のスカラー SSA 値は、生存区間（ブロック順の凸包）が重ならない限り R13〜R27 へ線形スキャンで割り当て（呼出しをまたぐ値は R21〜R27）、入りきらない値と i64・double・集約型はフレームに置きます。ネイティブ LLVM ターゲット並みのコード密度・実行速度は保証しません。

[`sdk/cpt32`](../../sdk/cpt32/README.md) のCライブラリを利用できます。`void irqc_dispatch(void)`がリンクされる場合は、起動時に全16 IRQベクタを登録します。共通入口は128-byteの8-byte整列フレームにSP以外の全レジスタを保存し、dispatcher呼出し後に復元して`IRET`します。SPはフレーム解放で復元します。通常のC関数をベクタへ直接置いたり、R30を任意のアセンブリで破壊したりしないでください。ライブラリ検証は`python sdk/cpt32/smoke/run.py --clang PATH`。

## 実行検証

```sh
python -m unittest discover -s tools/llvm-src32 -p 'test_*.py' -v
```

`CLANG` と `SRC32_TESTBENCH` で実行ファイルを指定可能。テストは独立した作業ディレクトリで実行し、リポジトリの BIOS／ディスク設定を引き継ぎません。
検証プロジェクトは成功時42を返します。失敗時は100番台=メモリ、200番台=整数、300番台=呼出／制御、400番台=64-bit整数。
O0/O1/O2 × Scalar/Cached/CachedRelaxed/Pipeline を検証します。ほかに phi の循環コピー、長距離分岐、非ゼロ origin、診断、ASM再アセンブル、CMakeのヘッダー再ビルドを検証。
最適化後も残る static helper の `fastcc` 呼出と、実際の Furnace v2 stream を使う C SGUB driver の O0/O1/O2 × Pipeline（IRQ有効化・PCM初期化・周波数・音量）も検証します。テストベンチの初期化用5000万サイクルでは Scalar の `-O0` による全PCM初期化が終わらないため、このストリーム検証は Pipeline を使用します。
SGUB の密な初回リセット処理は、未最適化では1フレームのCPU予算を超えます。このテストは `--irq-drain-cycles 40000000` を指定し、通常のフレーム実行後に最大4000万サイクルだけ IRQ 復帰を待ってから毎フレームのメモリを検査します。待機中はVSyncを追加せず、VDPもtickしません。これは処理完了後の互換性検証であり、実時間再生の速度保証ではありません。

手動実行は **BIOSを設定していない作業ディレクトリ** から:

```sh
/path/to/src32_testbench /absolute/path/conformance.wax 42 --cpu pipeline
```

`src32_testbench --skip-render-checks` は R1 の期待値検査を省くため、この結果検証には使いません。
`--irq-drain-cycles N` は既定では無効です。有効時はCPUのIRQ許可状態が復帰するまで追加実行し、上限に達したらエラーにします。IRQを禁止したままの処理や復帰しないハンドラも成功扱いにしません。通常のフレーム予算での検証には指定しないでください。

## 根拠

- [SRC32 ISA](../../doc/spec_CPU.md)
- [WAX形式](../../doc/spec_WAX.md)
- [LLVM Language Reference](https://llvm.org/docs/LangRef.html)
- [llvmlite ModuleRef](https://llvmlite.readthedocs.io/en/latest/user-guide/binding/modules.html)
- 旧調査: [LLVM IR→SRC32 計画](../../doc/llvm_ir_to_src32_plan.md)
