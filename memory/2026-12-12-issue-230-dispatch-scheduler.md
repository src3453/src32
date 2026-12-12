# llvm-src32 の Extension D スケジューラ（`--dispatch-width`）

`tools/llvm-src32/sched.py`。出力段の `backend._Code` が基本ブロック単位で命令をためて並べ替え、`DIS` を挿入する。

- **`_Code.lines`／`pc` は読むと flush する property**。出力中に `len(c.lines)` を読むと、そこで並べ替えの区間が切れる。行番号で後から書き換える命令列（起動時の `R28` の `LDIH`/`LDIL`）は `c.unscheduled()` で囲む。
- アドレスの `LDIH`/`LDIL`（PIC は `ADD` も）は隣接していないと v3 の再配置が壊れるので `glued` で固定する。間に `DIS` が入らないよう、先頭はサイクルの末尾、後続は単独で発行する。
- 正しさは並び順だけで決まる（`DIS` はヒント）。メモリアクセスは MMIO の可能性があるので順序を変えない。SP の書き換えもアクセスと同じ扱い（フレーム解放後にその場所を読むと割り込みに壊される）。
- 解釈できない命令は区切りになる。新しい命令を backend が出すようにして組にしたければ `sched.decode` に足す。
- 実測（2026-12-12、`dispatch` CPU、`bench-c-rust` の C カーネル 6 本）: 幾何平均で -O2 1.25 倍、-O0 1.19 倍、コード +7%。事前測定の「ブロック内並べ替え」1.31 よりは低い。
- 既定は無効。拡張 D のない CPU では `DIS` が 1 サイクルになる（`pipeline` で 1〜2 割遅くなる）。Foundation 全体を有効にすると FNDBOOT が約 2.28 MiB になり上限 2 MiB を超える。
- chibicc（ゲストの `cc`）と solc は未対応。
- 検証: `python -m unittest test_sched test_toolchain.ToolchainTests.test_dispatch_schedule`。全経路の確認は、`dispatch_width` の既定を一時的に 2 にして `test_toolchain` と Foundation のテストを流し、無効時と失敗の一覧を比べる。
