# objview（OBJ ビュアー）、libobj、`VPU_WRITE_PART`（Issue #216）

- 構成: `foundation/lib/obj`（WAL `obj` 1.0、読み込みだけ。画像は読まない）、`foundation/bin/objview.c`（stb_image と `/dev/vpu`）、例は `examples/foundation-objview`。
- `/dev/vpu` の `ST_WRITE` は 1 コマンド 1024 語までで、テクスチャは約 45×45 が限界だった。`VPU_WRITE_PART`（`0x1605`、`fnd_vpu_upload`）は `TEXTURE_UPLOAD`／`MODEL_UPLOAD` だけを分割して送る。送りかけの間は他の語が FIFO に入ると壊れるので、`ST_WRITE` と `SET_RESOLUTION` は BUSY。`ST_WRITE` の契約は変えていない。
- モデルは 1 回の `MODEL_UPLOAD` にまとめる。1 フレームは `CLEAR`、行列 3 つ、`DRAW_MODEL` の 1 回の書き込みで済み、描きかけが表示されない。
- **コンソールの既定は 80 桁（640×240）で、320×240 の VPU は左半分に出る**（PCG モードの合成は拡大しない）。全画面にするには `FND_CON_SET_DISPLAY` を 40 桁（`-h` は 8x16）に切り替える。切り替えで画面の文字が消えるので、警告は終了後に表示する。
- （2026-12-13 訂正）エミュレータの VPU は `SET_STATE` 2（背面カリング、値 0/1）に対応している。以前はカリング指定が COMMAND_ERROR になった。libgl は使っている（`memory/2026-12-13-issue-234-foundation-libgl.md`）。soft reset はライト、テクスチャ、モデルを消さないので、アプリは 8 個のライトをすべて設定する。
- テクスチャの alpha は不透明にする。VPU はブレンドせず、透明な画素は下のコンソールが透ける。
- `tests/vpu/guest.c` の `t` モードは描いた三角形を画面で確かめるので、描画の後に `VPU_RESET` を呼ぶ検査を足さない（面が消える）。
- `foundation/tests/launcher` の 2 件（`keymap` の説明なし、`run.py` の引数転送）は、この変更の前から失敗している。
- Windows の確認環境の Clang は 20.1.8、llvmlite は LLVM 22 だったが、`-O1` のビルドは通った。
- 検証: `python -m unittest discover -s foundation/tests/objview`、`-s foundation/tests/vpu`（どちらも `FND_MM=nommu` でも）、`-s foundation/tests/shell`。
