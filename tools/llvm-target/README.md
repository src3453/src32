# SRC32 の LLVM ターゲット（MC 層と lld）

LLVM に SRC32 ターゲットを足す作業のうち、アセンブラ・逆アセンブラ・ELF オブジェクトの出力を検証するテストです。ターゲットの実体はこのリポジトリではなく、隣のチェックアウト `llvm-project`（LLVM 22.1.8、ブランチ `src32`）にあります。規約は [doc/spec_ABI.md](../../doc/spec_ABI.md)、命令は [doc/spec_CPU.md](../../doc/spec_CPU.md) が正です。

現状は **MC 層と lld** です。コード生成（`llc`、Clang）はまだありません。`LLVMInitializeSRC32Target` は空の置き場です。

## ビルド

LLVM は実験的ターゲットとして足してあります。Windows（MSVC、Ninja）の例:

```
cmake -G Ninja -S llvm-project/llvm -B llvm-build -DCMAKE_BUILD_TYPE=Release ^
  -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_TARGETS_TO_BUILD= ^
  -DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=SRC32 -DLLVM_ENABLE_PROJECTS=
ninja -C llvm-build llvm-mc llvm-objdump llvm-readobj lld
```

`-DLLVM_ENABLE_PROJECTS=lld` を付けます。

## テスト

```
SRC32_LLVM_MC=<llvm-mc> SRC32_LLVM_OBJDUMP=<llvm-objdump> SRC32_LLD=<ld.lld> python -m unittest discover -s tools/llvm-target
```

指定がなければ skip します（skip を通過と報告しないこと）。

- `mc_all.a` は全命令の形を並べたソースで、`tools/asm/asm.py` と `llvm-mc` の出力がバイト単位で一致することを確かめます。**asm.py が正**です。
- 逆アセンブル結果を再び組み立てて、同じバイト列になることを確かめます。
- 再配置の番号・addend・演算子は psABI §5、§7 のとおりであることを確かめます。

## 構文

asm.py のソースをそのまま受けます（大文字の命令、`R0`〜`R31`、`SP`／`FP`／`GP`／`LR`、`[R2 + 16]`、ストアはアドレス先でもレジスタ先でも可）。LLVM としての追加は次のとおりです。

- 再配置演算子は `%hi(sym)`、`%lo(sym)`、`%pcrel_hi`、`%pcrel_lo`、`%got`、`%got_hi`、`%got_lo`、`%gotoff_hi`、`%gotoff_lo`、`%tprel`、`%tprel_hi`、`%tprel_lo`、`%got_tprel`、`%got_tlsgd`、`%call`、データの `sym@plt`。`LDIH`／`LDIL` だけは、演算子なしのシンボルを `%hi`／`%lo` として受けます（asm.py と同じ）。
- 分岐先に書いた**数値は、次の命令からの生の変位**です（asm.py の `R!n` と同じ意味）。asm.py は数値を絶対番地として扱うので、ここだけ違います。逆アセンブルの出力はこの形で、組み立て直すと同じバイト列になります。
- 拡張は `-mcpu` で選びます。`generic` は Base + A、L、M だけで、`cpt32` は F、a、S、I、P をすべて持ち、`cpt32-dispatch` はさらに D（`DIS`）を持ちます。
- **Short モードの逆アセンブルは `-mattr=+short-disasm`**（`llvm-objdump --mattr=+short-disasm`）で切り替えます。Short モードは `JMPS` などの実行で決まるので、バイト列だけでは見分けられません。マッピングシンボルは未定義です。

## 落とし穴

- 命令語は big-endian なので、`imm16` はバイト 2〜3 にあります。fixup は `SRC32AsmBackend::applyFixup` が自前で書き込みます。
- PC 相対の fixup は MCFixup の生成時に PCRel を立てます（LLVM 22 では FixupKindInfo の flags では決まりません）。立てないと同じセクション内の分岐が解決されず、再配置が残ります。
- 分岐の変位は 4 の倍数（Short は 2 の倍数）でなければエラーです（psABI §7.1）。Short の命令の後に Normal の命令を置くときは `.p2align 2` を入れてください。

## lld（`ld.lld -m elf32src32`）

実装は `lld/ELF/Arch/SRC32.cpp` と `Thunks.cpp` の `SRC32Thunk`。`test_ld.py` が確かめます。

- 既定のイメージベースは 0x10000、ページは 4096。`.text` を 0 に置くフラットなバイナリは、リンカスクリプトと `--oformat=binary` で作ります（`test_ld.py` の `SCRIPT`）。
- JAL の呼び出しが ±32 KiB を超えるとサンクを置きます（`LDIH`／`LDIL`／`JR R12`、PIC は 7 命令）。サンクは R11、R12 だけを壊し、R31 は保ちます。条件分岐（`BR16`）にはサンクがなく、範囲外はエラーです。
- PLT は遅延束縛なしで、スロットを読んで `JR R12` します（非 PIC は 16 byte、PIC は 32 byte）。`.got.plt` に先頭の予約項目はありません。
- 共有ライブラリは `GLOB_DAT`／`JUMP_SLOT` を出すところまで確かめました。**動的ローダ（実行時の解決）、TLS の緩和、`--relax` は未実装・未検証**です。

## コード生成と Clang（`--target=src32`）

llvm-project（`src32` ブランチ）の `llvm/lib/Target/SRC32` のバックエンドと、`clang/lib/Basic/Targets/SRC32.*`、`clang/lib/CodeGen/Targets/SRC32.cpp`（ABIInfo）。`test_cc.py` が確かめます（`SRC32_CLANG`、`SRC32_LLD`、`SRC32_TESTBENCH` を指定。なければ skip）。

- ビルド（Windows、MSVC）: `-DLLVM_ENABLE_PROJECTS="lld;clang"`、`-DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=SRC32`、`-DLLVM_TARGETS_TO_BUILD=`。日本語ロケール（コードページ 932）では `CL=/utf-8` が要ります（clang の `UnicodeCharSets.h`）。
- 検証内容: 整数演算 4750 通りを `-O0`／`-O1`／`-O2`、64 bit 演算 900 通り、符号拡張ロード・ビットフィールド・switch（ジャンプテーブル）・構造体コピー・除算、そして `rt/abi_stubs.s`（手書きアセンブリ）と `rt/abi.c` による ABI の突き合わせ（doc/spec_ABI.md §4 のとおりに R1〜R8・スタックを設定／検査する）。すべて testbench で実行します。
- 実行時: `rt/crt0.s`（`_start`、SP = 0x00800000）、`rt/rt.c`（memcpy などと 64 bit 除算）、`rt/link.ld`。
- 段階 4: 可変長引数（入口の SP の直下 32 byte に R1〜R8 を退避。`va_list` は次の語を指す）、インラインアセンブリ（制約 `r`、`m`、`I`（符号付き 16 bit）、`K`（符号なし 16 bit）、`{r5}` 形式のレジスタ指定、clobber）、アトミック（拡張 a がある `-mcpu` で 4 byte まで。`CAS`／`ASWAP`／`AADD`、他の演算と 1・2 byte は `CAS` ループ、`FENCE` は plain な load/store の前後だけ）。拡張 a のない `generic` では `__atomic_*` の libcall になる（ランタイムは未提供）。
- 未実装（段階 5 以降）: PIC、TLS、浮動小数点（`float`／`double` はソフトフロートの libcall も未整備）、条件分岐の範囲拡張、FP／RA チェーンの規約どおりの配置、末尾呼び出し、`byval`、64 bit のアトミック（`libatomic`）。
