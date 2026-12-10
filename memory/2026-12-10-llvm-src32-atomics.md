# llvm-src32 のアトミック（Extension a）

仕様は `doc/spec_CPU.md` §4.9、対応表は `tools/llvm-src32/README.md` の「アトミック」節、
実装は `tools/llvm-src32/atomics.py`。

- `CAS`／`ASWAP`／`AADD` はそれ自体が seq_cst なので `FENCE` を足さない。`FENCE` は
  `load atomic`／`store atomic`／`fence` と、`CAS` に到達せず失敗する 8/16 bit の
  compare-exchange だけ。
- 8/16 bit のビット位置は `((addr & 3) ^ (4 - size)) * 8`（big-endian）。
  `test_atomic_operations_from_c` は全位置で隣の byte が変わらないことも確かめる
  （little-endian の位置にすると落ちることは確認済み）。
- `float` の `atomicrmw fadd` 等は Clang が実際に出す（`__atomic_fetch_add`）。`--no-fpu` では
  CAS ループ内で SoftFloat を呼ぶので、`_Function.calls_out` と `fp.instruction_routines` に
  `atomicrmw` を入れてある。ループの状態はレジスタが壊れるので SP の下に置く。
- 64 bit は未対応。Clang は `_Atomic long long` の `+=` を `atomicrmw ... i64` にするが、
  `double` や大きい構造体は `__atomic_load` などのライブラリ呼び出し（未定義シンボル）になる。
- Rust は `rust/src32-none.json` の `max-atomic-width` が 32。`singlethread: true` でも
  LLVM IR にはアトミックが残るのでそのまま lowering できる。
- 無効化オプションは作っていない（ユーザーモードに正しい代替手段がない）。
- testbench はリポジトリルートで実行すると `config.yaml` の BIOS が起動して
  `program did not halt` になる。BIOS のない directory で実行する。
- 2026-12-10 時点で `test_toolchain.py` の `test_foundation_*` 18 件は変更前から失敗する
  （カーネルのソース一覧に `slink.c` などがなく、`undefined external function`）。
- 検証: `cd tools/llvm-src32 && python -m unittest test_toolchain -k atomic` と
  `python -m unittest discover -s tools/llvm-src32 -p test_rust.py`。
