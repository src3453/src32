# CNET アドレス表記を 16 進既定・先頭 `!` で 10 進にした

- 日付: 2026-12-04
- Issue: https://github.com/src3453/src32/issues/214

## 決めたこと

- `NET.NODE` は **16 進が既定**。文字列の先頭に `!` を付けると NET・NODE が 10 進（`!65535.65535`、`!.18`、`!18`）。**SOCK は常に 10 進**（`0001.ABCD:255`）。出力はフル表記 `%04X.%04X[:%u]`。正は `doc/spec_NET.md` §2。
- 2026-11-23 の「10 進既定・末尾 `H` で 16 進」（`2026-11-23-cnet-decimal-address-notation.md`）はこれで置き換えた。旧表記は受け付けない。
- 10 進の印は最初 `#` の指示だったが、Foundation シェルや bash のコメントと干渉するためユーザーが `!` に変えた。Foundation シェルは `!` を特別扱いしない。ホストの bash 対話シェルでは履歴展開になるので単引用符で囲む。
- `config.yaml` の `network`／`node` は YAML の整数で、この表記ではない（`node: 16` は 10 進の 16 = `0010`）。

## 表記を持つ場所

`foundation/lib/cnet/cnet.c`（WAL の ABI は 1.1 のまま）、`foundation/bin/cnet.c` の `recv SOCK`、`telnet.c` の既定ブリッジ、`tools/l3p/l3p.py`（`--net`／`--node`／`--allow` も使う）、`examples/wasm-cnet` のパネル（Node hint 入力と、10 進にしたソケット表示。`tests/cnet.rs` が見る）。

## 検証

`tools/l3p`（25）、`tools/cnet-bridge`（14）、`tools/cfp-server`（32）、`cargo test --release --test cnet`（8、先にカードを wasm32 でビルド）、`foundation/tests/cnet`（13）、`foundation/tests/cfp`（5）。Windows では `CLANG="C:/Program Files/LLVM/bin/clang.exe"`。`FND_MM=nommu` は実行していない。`tools/l3p` と `tools/cfp-server` は各 7〜8 分かかるので別々に実行する（まとめると 10 分の上限を超える）。
