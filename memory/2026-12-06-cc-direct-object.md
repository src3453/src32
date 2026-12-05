# cc がオブジェクトを直接書く（`cc -c`、`tools/chibicc/emit.c`）

契約は `doc/spec_Foundation_cc.md` §1・§2.1。GitHub Issue はこの作業でも作成していない（前の作業で作成が拒否されたため）。

## 内容

- `codegen.c` は文字列ではなく `emit.c` の `as_*` を呼ぶ。`emit.c` は `-S` ではアセンブリ、`-c` ではオブジェクトを書く。`/bin/cc` は `.c` を `.a` にせず `/bin/asm` も呼ばない。SDK のビルド（`foundation/lib/cc/build.py`）も `-c`（`crt0.a`・`syscall.a` だけ `asm.py`）。
- testbench `--cpu cached` の実測（frame）: 487 行は `cc -S` + `asm` が 703 → `cc -c` が 251、`.wax` まで 726。`hello.c` は 116 → 81、`.wax` まで 497。
- 測り方: コマンドの後ろに `; echo M$?` を付けて打ち、`--frames` を二分探索して `--dump-pcg` に `M0` が出る最初の frame を探す。

## 契約と落とし穴

- `-c` の出力は、`-S` の出力を `asm.py` でオブジェクトにしたものと **byte 単位で一致**させる。`python -m unittest discover -s tools/chibicc` が SDK の全ユニットと遠い分岐で確かめる。コード生成に命令の形を足すときは `emit.c` に関数かオペコードを足し、このテストを走らせる。
- そのため `emit.c` は asm の中継コードの形（条件分岐は `分岐; JMP; LDIH; LDIL; JR R14`、無条件は `JMP/JAL; LDIH; LDIL; JR/JALR R14`）と反復の仕方、定義の順（名前順）、外部シンボルの順（最初の参照順）をまねている。asm 側を変えたら `emit.c` も変える。
- `emit.c` に渡す名前は `as_close` まで生きている必要がある（複写しない）。
- オブジェクトではインラインアセンブリを誤りにする（仕様上も非対応）。`-S` は今までどおりそのまま出す。
- オブジェクトを書く途中の誤りで空の `.o` を残さないよう、`main.c` は `atexit` で消す。`/bin/cc` の libc の `atexit` は 8 個まで。
- ベアメタル用の `tools/chibicc/cc.py` はアセンブリを連結して raw イメージにするので、今も `-S` の経路。

## 検証

`python -m unittest discover -s tools/chibicc`、`python -m unittest discover -s foundation/tests/cc`。
