# SRC32 ELF psABI の草案（ネイティブ Linux 移植の前提）

仕様は `doc/spec_ABI.md`（Revision 0.2、草案、未実装）。§13 の 8 項目は 2026-12-20 に利用者が草案の選択のまま進めると決めた（無印の `char` は符号なし、など）。LLVM ターゲットで確かめるまで `e_flags` の版は 0。

- **既存の call ABI 1／2 とは別物**で、Foundation は変えない。64-bit の戻り値は psABI が R1 = 上位、call ABI 1／2 が R1 = 下位。アセンブリを移すときに間違えやすい。
- `LDIH` は下位 16 bit を、`LDIL` は上位 16 bit を保つ。`%ha` の補正は要らないが、`LDIH` + `LD` のオフセットという 2 命令の形は使えない。
- PC 相対の加算命令がないので、PC は `JAL .+4` で取る。PLT とサンクは R11 に戻り番地を退避し、R12 で飛ぶ。R31 を壊したまま飛ばないこと。
- `JAL` は ±32 KiB しか届かない。カーネルの規模では足りないので、3 命令の呼び出し（`medium`）を既定にした。
- カーネルは R30 を使えない（例外スロットの `JR R30`）。ユーザーの TLS ポインタを R30 にできるのは、R28〜R30 が U/S でバンクされているから。
- `SYSCALL` の即値の番号は 0〜255 なので、Linux の番号は R8 で渡す。
- NOMMU で static PIE を使う案は、Linux 側のローダの対応を確認していない。

検証: PIC の GOT 取得、GOT 経由の呼び出し、PIC PLT、initial exec TLS、可変長引数の命令列を `tools/asm/asm.py` で手書きし、`src32_testbench` の scalar／cached／pipeline で確かめた（リポジトリには入れていない）。再配置型、動的リンク、DWARF、Linux の規約は、実装がないので検証していない。
