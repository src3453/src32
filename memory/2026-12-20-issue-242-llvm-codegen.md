# LLVM の SRC32 ターゲット: コード生成と Clang（段階 3）

llvm-project の `src32` ブランチ。整数コード生成、呼び出し規約（doc/spec_ABI.md §4）、Clang のターゲット。`tools/llvm-target/test_cc.py` が整数・64 bit・ABI を testbench で実行して確かめる。段階 1・2 は [2026-12-20-issue-242-llvm-mc-layer.md](2026-12-20-issue-242-llvm-mc-layer.md)。

## 落とし穴
- **`.td` の include や置換は CRLF で外れる**。Python の `str.replace` は黙って何もしない。置換後に `assert a in s` を入れる。`SRC32CallingConv.td` を include し忘れると `CSR_SaveList` などが未定義になる。
- **MC 層の `.td` を変えたら AsmParser／Disassembler／MCTargetDesc の `.cpp` も再コンパイルが要る**（命令番号が変わる）。ninja が気づかず、`llvm-mc` が "Cannot print this instruction" で落ちたことがある。`touch` してから build。
- **MSVC のコードページ 932 では clang が UTF-8 のソースで落ちる**。`CL=/utf-8`。
- **戻りアドレスは仮想レジスタで運ぶ**。`PseudoRET` が R31 を使うだけだと、プロローグ前の検証で "Using an undefined physical register"。`LowerFormalArguments` で R31 を live-in の仮想レジスタに写し、`LowerReturn` で戻す。R31 は CSR に入れない（呼び出しで壊れる）。
- **Clang の ABIInfo は void を先に弾く**。弾かないと `isPromotableIntegerTypeForABI(void)` が真になり、`ret void` が `i8` を返す関数になる。
- **`MULHU` は命令がない**。`MULH` と符号の補正（`a<0 ? b : 0`、`b<0 ? a : 0`）で `Pat` を書く。これで 64 bit 乗算は libcall なしでインライン展開される。
- **64 bit 除算とメモリ関数は `setLibcallImpl` で名前を与える**（LLVM 22 は triple ごとの表を使うので、未知の arch は何も持たない）。実体は `rt/rt.c`。
- **`SHL_PARTS`／`SRL_PARTS`／`SRA_PARTS` は Expand**。`BR_JT` は `MVT::Other` でも Expand にしないと選択できない。
- 負のオフセットの定数は `getSignedTargetConstant`。`getTargetConstant` は `APInt` の assertion で落ちる。
- 構造体は 8 byte 以下ならワードで渡す（メモリの内容を LD で読む形。3 byte なら上位 3 byte に入る）。8-byte 整列の引数は偶数番目のワードから始まる（`CC_SRC32` を C++ で書いてある）。sret は R1 で渡し、呼ばれた側が R1 に返す。
- クライアント側の既定: char は unsigned、フレームポインタは既定で使わない（`CommonArgs.cpp`）。

## 未実装
可変長引数（`LowerFormalArguments` が `report_fatal_error`）、atomics、PIC、TLS、浮動小数点、条件分岐の範囲拡張（±32 KiB を超えるとエラー）、FP／RA チェーンの配置（§4.6）、末尾呼び出し、`-fno-builtin` なしの組み込み関数の最適化の確認。

検証: `SRC32_CLANG=…/clang.exe SRC32_LLD=…/ld.lld.exe python -m unittest discover -s tools/llvm-target`（32 件）。Issue は作っていない（#242 の作業の一部）。

## 段階 4: 可変長引数、インラインアセンブリ、アトミック
- **可変長引数**: 退避領域は `MFI.CreateFixedObject(4, -32 + 4*i)`（入口の SP からの負のオフセット）。PEI が自動でフレームを広げる。名前付き引数が 8 語を超える関数は、`va_list` を `CCInfo.getStackSize()` の固定オブジェクトにする。`VASTART` だけ Custom で、`VAARG`／`VACOPY` は Expand。
- **アトミックのストアは `(val, ptr)` の順**（LLVM 22 の `atomic_store_*` PatFrag）。逆に書くと値とアドレスが入れ替わった `ST` が出て、しかも通ってしまう。
- `FENCE` に `mayLoad`／`mayStore` を付けると `atomic_fence` のパターンが "doesn't match mayStore" で通らない。`hasSideEffects` だけにする。
- 拡張 a が単独で seq_cst なので、`AtomicExpand` の fence は plain な load／store の前後だけ（`emitLeadingFence`／`emitTrailingFence` を上書き）。`shouldExpandAtomicRMWInIR` は 4 byte の xchg／add／sub 以外を `CmpXChg` にする。1・2 byte は `setMinCmpXchgSizeInBits(32)` で語単位の CAS ループになり、ビッグエンディアンのシフト量は AtomicExpand が正しく出す（`~addr & 3` を 8 倍）。
- Clang 側は `MaxAtomicInlineWidth` を `+a` のときだけ 32 にする。0 のままだと `-Watomic-alignment` の警告が出て libcall になる。
- インラインアセンブリは `PrintAsmOperand`／`PrintAsmMemoryOperand`（`[Rn + off]`）が要る。Clang 側の `validateAsmConstraint` に `m`、`I`、`K` を足さないと "invalid input constraint" になる。
- 浮動小数点がまだないので、可変長引数のテストに `double` は入れていない（`(long long)double` が libcall で落ちる）。

## 段階 5: 浮動小数点、DWARF、PIC、TLS
- **GPR に `f32` を足すと、整数の `Pat` が全部あいまいになる**（"Could not infer all types"）。`(i32 GPR:$a)` と `(i32 R0)` を書く。入れ子の出力 dag は `(i32 (ADDI ...))` と型を付ける。`PseudoSelect` は `PseudoSelectF` を別に作る。
- 呼び出し規約では `f32` は `BCvt` で `i32` として運ぶ。`double` は型の分割と `i64` と同じ経路（上位語が先、先頭の語だけ 8 byte 整列）に乗るので、追加の規則は要らなかった。
- ソフトフロートの libcall は `setLibcallImpl` で名前を全部与える。比較の述語は名前から決まる。
- **戻りアドレスは R31 を CSR に戻し、`PseudoRET` は R31 を使うと宣言しない**。仮想レジスタで運ぶ方法は呼び出しのある関数で二重に保存する。CFI の `.cfi_offset R31` も CSR の退避位置が要る。
- DWARF は CIE（`code_alignment_factor` 2、戻り番地の列 31）が元からあり、足りなかったのはプロローグの `.cfi_def_cfa_offset`／`.cfi_offset` と、`object::resolveRelocation` への SRC32 の登録（`llvm-dwarfdump` が "failed to compute relocation" を出す）。リンカスクリプトに `.eh_frame` を書かないと、孤児セクションが 0 番地に置かれ、フラットなバイナリの先頭が `_start` でなくなる。
- PIC: `PseudoLAGOTOFF` は `rd` を GOT のレジスタと別にしないと壊れる（`@earlyclobber $rd`）。GOT のレジスタは `LowerFormalArguments` で入口ブロックの先頭に疑似命令を置いて作る。ジャンプテーブルは絶対アドレスなので PIC では無効にする。動的な再配置（`R_SRC32_RELATIVE`）がないので、静的リンクした PIC しか実行できない。
- TLS: `getTargetGlobalAddress` は TLS の変数には `TargetGlobalTLSAddress` を作るので、`Pat` は `tglobaltlsaddr`。**`ld.lld --oformat=binary` は `.tbss` を落として TLS のオフセットを変える**。`ld.lld` で作った ELF から `llvm-objcopy -O binary` で平らにする（テストは最初これで 1 時間はまった）。

## 実コード検証（`test_realcode.py`）
- `foundation/lib/crypt`（SHA-256、HMAC、HKDF、ChaCha20-Poly1305、X25519）、`rle`、`lzma`（SDK のデコーダとエンコーダ）を -O0/-O1/-O2/-O3/-Os でビルドし、ホストの Python（hashlib、hmac、cryptography、lzma）が作った答えと実行結果を突き合わせた。コンパイラの不具合は見つからなかった（X25519 は 64 bit 乗算・桁上げを大量に使う）。
- `foundation/lib/{cc/libc,gl,stb,...}` と chibicc、PikaPython は -O0〜-O3 でクラッシュなくコンパイルできる（stb などは math.h の宣言がないだけ）。
- 落とし穴はテスト側にあった: `cpt_lzma_*` の `work` は 8 byte 整列が必要（`__attribute__((aligned(8)))`）、エンコーダは辞書 4 KiB でも作業領域が約 900 KB 要る。実行に数百フレームかかるので `Program.run(frames=)` を足した。
