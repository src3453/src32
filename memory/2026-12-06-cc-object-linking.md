# ゲスト内の cc を速くする（SDK のオブジェクト化と asm の字句処理）

契約は `doc/spec_Foundation_cc.md` §1.3・§2.1。GitHub Issue はこの作業では作成していない。

## 時間の内訳（testbench `--cpu cached`、1 frame = 80 万サイクル）

- 変更前の `cc hello.c` は約 4400 frame。ユーザーのファイルの翻訳は約 70 で、約 3000 がリンク後 730 KB のアセンブル、残りの約 1350 の大半がその読み書きだった。
- 変更後は約 550。翻訳とアセンブルで約 100、リンクで約 450（208 KB の `.wax` の書き出しだけで約 190）。
- 488 行のプログラムでは、翻訳約 410、`asm` で `.o` 約 390、リンク約 500。その後 `cc` がオブジェクトを直接書くようにした（`2026-12-06-cc-direct-object.md`）。
- ディスクへの読み書きは 1 KB あたり約 0.5〜1 frame。`/tmp` は 48 KiB の RAM ディスクで、一時ファイルには使えない。

## 契約と落とし穴

- オブジェクトの形式は `asm.py` の `object_file`、Rust の `Assembler::object_file`、`tools/chibicc/emit.c`、`link.c` の 4 か所が持つ。`asm.py` と Rust は出力が一致する必要がある（`tools/solc-rs/test_parity.py` の `test_objects`）。SDK の全ユニットでの一致もこの作業で確かめた。
- オブジェクトでは、ラベルを絶対値で使えるのは `LDIH`／`LDIL`／`.DWORD` だけ。他の場所は黙って 0 起点の値にせず誤りにする。
- 他ユニットへの分岐は常に中継コードを通す（距離が分からないため）。
- コードとデータの境目は `cc` の出力の `; @data` の行。コメントなので、オブジェクト以外の出力では無視される。
- `link.c` はホスト（little-endian）でも動くので、値は byte 単位で読み書きする。

## asm の速度

- llvm-src32 では `core` の文字検索（`split([..])`、`split_once(char)`、`trim_start_matches`）が 1 byte あたり百命令以上かかる。変更前は命令の約 70% が行の分解だった。字句処理は byte 単位で書き、非 ASCII のときだけ復号する。
- 字句処理の変更後、730 KB の `asm` は約 2980 → 約 2020 frame（読み書きを含む）。
- ユーザープロセスは `tools/pcprof` で関数に分けられない（どのプロセスも同じような仮想アドレス）。クレートを `include_str!` で入力を埋め込んだベアメタルのイメージにして `--cpu pipeline --profile-pc` を使い、`pcprof.py report` に `--save-temps` の出力を渡すと分けられる。

## テストの注意

- コマンドの実行中に `--type` した長い行は途中で切れる。`foundation/tests/cc` の後半の行は、前のコマンドが終わる frame まで待って入力している。
- 検証: `python -m unittest discover -s foundation/tests/cc`、`python -m unittest discover -s tools/solc-rs`、`python -m pytest tools/asm/test_asm.py`。
