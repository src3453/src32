# SRC32 の LLVM ターゲット（MC 層）

LLVM に SRC32 ターゲットを足す作業のうち、アセンブラ・逆アセンブラ・ELF オブジェクトの出力を検証するテストです。ターゲットの実体はこのリポジトリではなく、隣のチェックアウト `llvm-project`（LLVM 22.1.8、ブランチ `src32`）にあります。規約は [doc/spec_ABI.md](../../doc/spec_ABI.md)、命令は [doc/spec_CPU.md](../../doc/spec_CPU.md) が正です。

現状は **MC 層だけ**です。コード生成（`llc`、Clang）、lld、`-march` の選択はまだありません。`LLVMInitializeSRC32Target` は空の置き場です。

## ビルド

LLVM は実験的ターゲットとして足してあります。Windows（MSVC、Ninja）の例:

```
cmake -G Ninja -S llvm-project/llvm -B llvm-build -DCMAKE_BUILD_TYPE=Release ^
  -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_TARGETS_TO_BUILD= ^
  -DLLVM_EXPERIMENTAL_TARGETS_TO_BUILD=SRC32 -DLLVM_ENABLE_PROJECTS=
ninja -C llvm-build llvm-mc llvm-objdump llvm-readobj
```

## テスト

```
SRC32_LLVM_MC=<llvm-mc> SRC32_LLVM_OBJDUMP=<llvm-objdump> python -m unittest discover -s tools/llvm-target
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
