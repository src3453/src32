# LLVM の SRC32 ターゲット: MC 層（アセンブラ・逆アセンブラ・ELF 出力）

ターゲットの実体は隣の `llvm-project`（LLVM 22.1.8、ブランチ `src32`、コミット `ce86f2f7b`）。ここには検証だけがある（`tools/llvm-target`、手順は同 README）。コード生成、lld、Clang はまだない。

- **asm.py が正**。`tools/llvm-target/mc_all.a`（全命令）を両方で組み、バイト列が一致することを `test_mc.py` が確かめる。ずれたら LLVM 側を直す。
- LLVM 22 の API は古い記事と違う。再配置の指定は `MCSpecifierExpr`（`%hi(x)`）、PC 相対かどうかは `MCFixup::create(..., PCRel)` の引数で、`FixupKindInfo` の flags ではない。PCRel を立て忘れると同じセクションの分岐が解決されず、再配置が残る。
- 命令語は big-endian で `imm16` はバイト 2〜3。`applyFixup` は自前で書く。再配置を記録した後の `Value` は、RELA では 0 に戻っている。
- 分岐先の数値は**生の変位**（asm.py は絶対番地）。逆アセンブルの出力を組み直すと同じバイト列になる。
- Short モードは命令を実行しないと分からないので、`-mattr=+short-disasm` で切り替える。マッピングシンボルは決めていない。
- 拡張は `-mcpu`（`generic` は Base + A、L、M だけ）。F、a、S、I、P を使うソースは `cpt32` で組む。
- 次の段階: lld の再配置・サンク・リンカスクリプト、整数のコード生成、Clang のターゲット（`doc/spec_ABI.md` の表を参照）。
