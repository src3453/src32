# LLVM の SRC32 ターゲット: MC 層（アセンブラ・逆アセンブラ・ELF 出力）

ターゲットの実体は隣の `llvm-project`（LLVM 22.1.8、ブランチ `src32`、コミット `ce86f2f7b`）。ここには検証だけがある（`tools/llvm-target`、手順は同 README）。コード生成、lld、Clang はまだない。

- **asm.py が正**。`tools/llvm-target/mc_all.a`（全命令）を両方で組み、バイト列が一致することを `test_mc.py` が確かめる。ずれたら LLVM 側を直す。
- LLVM 22 の API は古い記事と違う。再配置の指定は `MCSpecifierExpr`（`%hi(x)`）、PC 相対かどうかは `MCFixup::create(..., PCRel)` の引数で、`FixupKindInfo` の flags ではない。PCRel を立て忘れると同じセクションの分岐が解決されず、再配置が残る。
- 命令語は big-endian で `imm16` はバイト 2〜3。`applyFixup` は自前で書く。再配置を記録した後の `Value` は、RELA では 0 に戻っている。
- 分岐先の数値は**生の変位**（asm.py は絶対番地）。逆アセンブルの出力を組み直すと同じバイト列になる。
- Short モードは命令を実行しないと分からないので、`-mattr=+short-disasm` で切り替える。マッピングシンボルは決めていない。
- 拡張は `-mcpu`（`generic` は Base + A、L、M だけ）。F、a、S、I、P を使うソースは `cpt32` で組む。
- 次の段階: lld の再配置・サンク・リンカスクリプト、整数のコード生成、Clang のターゲット（`doc/spec_ABI.md` の表を参照）。

## lld（段階 2）

- 実装は llvm-project の `lld/ELF/Arch/SRC32.cpp`。MSP430 の `TargetInfo` を雛形にし、`Driver.cpp`（emulation `elf32src32`）、`ScriptParser.cpp`、`InputFiles.cpp`、`Target.cpp`、`Thunks.cpp` に登録した。`getIsRela` の一覧にも足さないと REL で出力される。
- 分岐の変位は次の命令から（`val - 4`、Short は `val - 2`）で、4（Short は 2）の倍数。未定義の weak は次の命令への分岐にする。
- `_start` を 0 番地に置くには、リンカスクリプトで `.text.start` を先頭にする。サンクは呼び出し側の近くに置かれるので、既定のままだと 0 番地がサンクになり、フラットなバイナリを testbench で動かすと壊れる。
- testbench の `--expect-final-mem-u8` は最初に外れた 1 つだけを報告する。ビッグエンディアンなので 32 bit 値の下位バイトは +3。
- 未実装: 動的ローダ、TLS の緩和（`adjustTlsExpr` は何もしない）、`--relax`、`R_SRC32_RELATIVE` を使う static PIE。
- 検証: `SRC32_LLVM_MC`、`SRC32_LLVM_OBJDUMP`、`SRC32_LLD` を指定して `python -m unittest discover -s tools/llvm-target`。
