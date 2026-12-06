# Rust 版 solc / asm

sol コンパイラ（`tools/solc` の compile 経路）と SRC32 アセンブラ（`tools/asm`、WAX v2 出力は `tools/wax`）の `no_std` Rust 移植です。Foundation 上で `.sol` や `.a` から `.wax` を作れます。sol VM と REPL は移植していません。

| ディレクトリ | 内容 |
|---|---|
| `asm/` | `src32-asm`: アセンブラ、WAX v2、`asm` のコマンドライン |
| `core/` | `solc-core`: 字句解析、フロントエンド、コード生成、stack depth 検査、`solc` のコマンドライン |
| `host/` | ホスト用の `solc` と `asm` |
| `fnd/` | Foundation 用の `/bin/solc.wax` と `/bin/asm.wax` |

## Foundation で使う

```sh
python foundation/run.py --build-only                  # lib/fnd.1.wal を作る
python tools/solc-rs/build.py target/solc --wal target/foundation-boot/root/lib/fnd.1.wal
python foundation/run.py --bin-dir target/solc/bin --root target/solc/root
```

```
solc hello.sol          # hello.wax を作る
./hello.wax
solc hello.sol -S       # hello.a を作る
asm hello.a -o two.wax
```

- Foundation の `solc` では `!abi_compat "Foundation"` が暗黙に宣言されます。ソースが `!abi_compat "bare"` を宣言すると不一致エラーです。
- `!include` は、含めるファイルの隣になければ `/lib/sol/` から探します。`build.py` は `foundation/fnd.sol` と `solstd/` を入れます。`libfnd.sol` は C のブリッジをリンクする必要があるので使えません。
- `/lib/sol/` のファイルの未使用関数の警告は表示しません。
- ビルド要件は [`sdk/rust/README.md`](../../sdk/rust/README.md) と同じです。

## ホストで使う

```sh
cargo build --release --manifest-path tools/solc-rs/host/Cargo.toml
```

`solc INPUT.sol [-o OUTPUT]` の出力は拡張子で決まります（`.wax` は WAX、`.a`／`.s` はアセンブリ、他は生イメージ）。`--foundation` で Foundation 上と同じ暗黙宣言になります。`asm` の既定の出力は `.wax` です（`asm.py` の既定は `.bin`）。`asm` は出力名が `.o` なら再配置できるオブジェクトを書きます（[doc/spec_Foundation_cc.md](../../doc/spec_Foundation_cc.md) §2.1）。

## Python 版との関係

Python 版が正です。同じ入力から同じアセンブリと同じバイト列を出します。コンパイラやアセンブラの意味を変えるときは両方を直し、次を通します。

```sh
python -m unittest discover -s tools/solc-rs                 # ホストでの一致（約 1〜2 分）
python -m unittest discover -s foundation/tests/solc         # Foundation 上の実行（testbench）
```

意図した違い:

- stack depth 検査は命令順の 1 回走査です（`core/src/stack.rs`）。成否は同じで、一部のエラー文言（pc や報告位置）が違います。
- 入力の誤りで Python 版が例外終了する場合は、エラーメッセージを返します。
- 生イメージの `.ORG` の詰め物は 16 MiB までです。
- 文字列リテラルの `\N{…}` と、CR／LF 以外の改行文字は扱いません。
