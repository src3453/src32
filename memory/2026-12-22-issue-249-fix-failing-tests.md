# 失敗していたテストの一括修正（#249、#151）

## テストを書くときの落とし穴

- `connect_pec_input` は別スレッドでキーを適用する。`cpu.run` を回すテストは `connect_pec_input_sync` を使う（非同期版だとキーが遅れて届き、strek_* と tb_load_live が失敗していた）。
- 例外 slot `0xFFFF0004/08/0C` は番地ではなく命令を 1 つ持つ（Revision 4.0）。S モードのハーネスは `JR R30` を置き、CAUSE で SYSCALL と fault を分ける（`test_sol_foundation.py`）。
- カーネルのソースを列挙するテスト（`test_toolchain.py`、`foundation/tests/{irq,perf,cpu}`）は、カーネルにファイルや外部関数を足すと壊れる。`minimal.c` は本物のドライバと一緒にリンクできない。
- サービスを足したら `foundation/tests/shell` の `ps`／`top` の期待値を直す。`top -n 2` は 30 行の画面に収まらず、1 回目の見出しは流れる。
- `PikaTests` はシェルのテストを全部継承する。ディスクのルートにファイルを足すと `ls` の列が変わるので `/usr` に置く。
- `--type`／`--key` のフレームは、ゲストの処理がその時点まで続いていることが前提（`wavplay` の停止、`chipdev keys`）。
- リポジトリ直下の `config.yaml` は開発者のローカル設定。`cpt32` の単体テストはゲスト機の構築でこれを読まない（`MACHINE_CONFIG`）。
- sol の WAX v3 はディスクの `/lib/fnd.1.wal`（v4）を import できないので、`examples/foundation-sol` は libfnd を静的にリンクする。

## llvmlite のヒープ破壊

`data.py` の `parse_type` は型ごとに補助モジュールと LLVM context を作る。GC が context を先に解放するとモジュールの解放でヒープが壊れ、`compile_module` を同じプロセスで呼んだあとに落ちる（Linux は終了コード 139、Windows は 0xC0000374）。`context.detach()` で context を解放しない。

## Windows で回すとき

- ホスト C のテストは MSVC ターゲットの Clang なので、`-fPIC` を付けず `-Wl,/export:名前` を並べる。読み込んだ DLL は消せないので `ignore_cleanup_errors=True`。
- Git Bash から pytest を回すと子プロセスが `WinError 6`／`50` で失敗することがある。Python から `stdin=subprocess.DEVNULL` で起動する。
- `tools/llvm-target` は SRC32 ターゲット入りの LLVM がなければ skip する（`elfutil.which_src32`）。

## 検証

`cargo test --release --no-fail-fast`（`--features jit` も）、`cargo test --release --features vpu-studio --bin vpu_studio`、各 `foundation/tests/*` と `tools/*` の `python -m unittest discover`、`python -m pytest tools/solc tools/asm tools/dsfs tools/wax`。
