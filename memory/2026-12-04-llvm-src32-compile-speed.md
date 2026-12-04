# llvm-src32 のコンパイル速度

`solc.wax`（post-LTO IR 約 10 万行）の生成が約 2分28秒 → 約 9秒、`asm.wax` が 24.6秒 → 3.2秒になった。出力はバイト単位で変わらない。

## 落とし穴

- llvmlite の `str(命令)` は呼ぶたびに関数全体の番号を振り直すので、関数サイズの二乗で遅くなる（全時間の半分を占めていた）。バックエンドは `irview.ModuleView` を通す。モジュールを 1 回だけ印字して命令テキストを切り出し、値は番地ごとに 1 つの `Value` にまとめて属性をキャッシュする。ビューの使用中はモジュールを変更しない。
- 型も `ModuleView.type` で 1 つにまとめ、`_bits` や `Layout._validate` の結果を型オブジェクトに覚えさせる。
- `parse_type` の名前付き型の一覧はモジュール単位でキャッシュできない。driver が `link_in` した後に型が増え、`use of undefined type` になる（`test_kernel_trap_context_switch_example` が落ちる）。
- `--pie` は 2 回コンパイルせず、`_Module.relink` が同じコードの fixup を `PIE_PROBE` 分ずらして解決し直す。コード生成に origin や stack top へ依存する即値を足すときは、fixup にするか `relink` で直す。直し忘れると driver の `relocations` の比較が誤る。

## 検証と計測

- 計測: `python -m cProfile -o prof.out tools/llvm-src32/driver.py <post-LTO IR> ...`（IR は `cargo_src32.py --emit-rust-ir`）。
- 高速化の確認は出力のバイト比較が確実: `python foundation/boot/build.py OUT` を変更前後で実行して `diff -r`。`foundation.img` だけは FS2 の時刻で毎回異なる。
- この作業時点で `test_toolchain` の `test_foundation_fork`（`slot=False`、12 件）は変更前から失敗していた（Windows、Clang 20.1.8、llvmlite の LLVM 22）。
