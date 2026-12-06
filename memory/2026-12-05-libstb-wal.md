# libstb（stb を Foundation の WAL「stb」にする）

- 上流は https://github.com/nothings/stb 。`stb_image_resize2` と `stb_sprintf` は `nothings/stb_image_resize`、`nothings/stb_sprintf` に移っていて、本体では `deprecated/` に古いコピーがあるだけ。更新時は 3 リポジトリから取り、`vendor/UPSTREAM.md` の commit も直す。vendor は無改変。
- WAL の静的データにはアドレスを置けない。stb_image_resize2 の関数ポインタ表（ファイル scope と関数内 static、`STBIR_chans` で複数回展開されるもの）は `gen_resize.py` が実行時代入に書き換える。ヘッダーは自分自身を include するので、`STBIR__HEADER_FILENAME` をコピーの名前にしないと vendor の表が使われ、末尾への追記もできない。
- 新しい公開関数を足すときは `gen_abi.py` の一覧に名前を足して実行する。`stbir_resize*` を増やすなら `resize.c` で `stbir__fnd_tables()` を呼ぶラッパーが要る（呼ばないと表がゼロのまま）。
- Clang は `floor`／`pow` などの呼出しを後段が扱えない intrinsic にするので、`compat/math.h` で別名にしている。libm はツールチェーンに `sqrt`／`fmod` しかないため `libm.c` に持つ。
- テストは「ホストで無改変の stb を実行した結果」と Foundation 上の結果の差分（`tests/stb/cases.c`）。出力は big-endian の byte 列にしてから比べる。
- 検証: `python3 -m unittest discover -s foundation/tests/stb`（環境変数 `CLANG`、`STB_TEST_FRAMES`）。
