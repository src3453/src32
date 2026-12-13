# libgl の GLSL ES 1.00 コンパイラとシェーダ API (#235)

仕様は `doc/spec_Foundation_gl.md` §5。検証はホストだけなら `python3 -m unittest discover -s foundation/tests/gl -p test_glsl.py`、通しは `foundation/tests/gl` を通常と `FND_MM=nommu` の両方で。

- **コンパイラ（`lib/gl/glsl*.c`）は libc も OS も使わない**ので、ホストの C コンパイラでテストする。テストは出力を `tools/vpu/vpuasm.py` の静的検証に通し、Python の小さな VSI インタプリタで実行する。命令を増やしたらインタプリタにも足す。
- **直線コード（SSA）にしている**。値はスカラーごとのレジスタ参照かリテラルで、swizzle とコンストラクタは命令を出さない。`if` は `CMP` の選択、ループは展開。FPGA は VSIv2 を持たないので、`IF`／`LOOP` は使っていない（`LDC` だけが VSIv2）。
- **Foundation のコマンドのスタックは既定 16 KiB**。再帰するコンパイラで 16 KiB だと `fault 80060002` で落ちた。大きいローカル配列は arena に置き、`GL_COMMANDS` は 32 KiB にした。GLSL を使うプログラムを足すときも同じにする。
- **nommu ではヒープを `heap_hint` で予約する**。コンパイラの arena（1.5 MiB）が取れず `out of memory` になった。いまは 640 KiB（失敗したら 1.5 MiB）で、`gldemo` は `heap_hint` 1 MiB。
- **定数バンクは固定機能と共有**。プログラムで描くと固定機能の定数を上書きするので、`constants_owner` を見て固定機能側が全部送り直す。定数を足すときもこの経路を通す。
- **一時レジスタの退避はない**。16 本に入らなければリンクエラー。割り当ては成分単位で詰めるが、`TEX`／`LDC` の結果は成分を動かせない。
- 命令は `MUL`＋`ADD` を `MAD` に融合していない。長いフラグメントシェーダが上限（VSIv1 64、VSIv2 128）に当たったら、ここが改善の候補。
- `test_objview.py::test_flat_shading_option` は今回より前から失敗する（`--type` に改行そのものを渡している）。
