# Rust 版 solc / asm（tools/solc-rs）

## 契約

- Python 版（`tools/solc`、`tools/asm`、`tools/wax`）が正。意味を変えたら Rust 版も直し、`python -m unittest discover -s tools/solc-rs` を通す。入力はリポジトリの `.sol`／`.a` と Python テストの文字列リテラル全部なので、Python のテストにケースを足すと比較対象も増える。
- Foundation の `solc` は `!abi_compat "Foundation"` を暗黙に宣言する（ユーザーの指定）。
- stack depth 検査はユーザーの指定で簡易な 1 回走査にした。Python のワークリスト版に戻さない。

## SRC32 の Rust で使えなかったもの

- `str::parse::<f32/f64>`: `core` の dec2flt が i128 を使う。`core/src/float.rs` が整数演算だけで丸める。
- `i64::checked_mul`: `llvm.smul.with.overflow.i64` は未対応。
- `format!` を含むコードで `llvm.bitreverse.i3` が出る。バックエンドに `bitreverse` を追加した（`tools/llvm-src32/backend.py`）。
- 再帰（`if`／`while` の入れ子）があるので、`--user-stack-size 0x40000` を指定する。ヒープは `--heap-hint 0x200000`。

## Python 版で気づいた癖（Rust 版も同じ挙動）

- `!keepfn` が効くのは、被演算子の名前が呼び出し解析で「呼び出し」に数えられるから。`kept_functions` は解析より後に埋まるので使われていない。
- 呼び出し解析の時点では `!define` はまだ登録されていない。マクロ値の関数名が残るのも、`!define` の被演算子が数えられるから。
- 関数がないプログラムの末尾が `if … end` だと、飛び先ラベルが出力されず "invalid control-flow target" になる。

## テスト実行（Windows）

- `CLANG="C:/Program Files/LLVM/bin/clang.exe"` を指定する（PATH にない）。
- Git Bash では `fs2.py ls img /src` のパスが Windows パスに変換される。
