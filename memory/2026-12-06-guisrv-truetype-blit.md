# guisrv の TrueType 文字（stb_truetype ＋ SGC BLIT ＋ グリフキャッシュ）

仕様は `doc/spec_Foundation_gui.md` §6.5 と `doc/spec_SGC.md`（`BLIT`）。

- **SGC に BLIT（opcode 0x17、6 words）を足した。** VRAM 上の 8 bit アルファ画像を INDEX8 面へ複写し、アルファ→ramp 添字（`C + (a*N >> 8)`、a=0 は書かない、N=1 は単色マスク）にする。INDEX8 専用、RGBA の面は FIFO_ERROR。RTL の SGC には無いので `gpu_timing.rs` の所要は見積もり（実測ではない）。`cargo test --lib devices::sgc`（`blit_maps_alpha_to_a_ramp_and_clips`）。
- **カーネルに `FND_SGC_POOL_WRITE`（0x120D）。** 窓プール（`0x240000〜0x3FFFFF`）へ CPU が byte を書ける唯一の経路。guisrv が atlas（グリフのアルファ）を置くのに使う。1 回 4096 byte まで。
- **atlas は窓プールの末尾。** `pool_alloc` が atlas の手前までしか割り当てない。設定は `/etc/gui.conf`（`font <id> <path> <px>`、`atlas <KiB>`）で、最初の窓か `GUIS_TEXT_METRICS` の時に 1 度読む（FS が上がった後）。
- **キャッシュ:** ASCII 0x21〜0x7E はセッション開始時に描いて固定、それ以外は JIT で LRU。スロットに adv／xoff／yoff／w／h を持つ。非 ASCII の検索は線形（最大 ~600 スロット）。
- **ランプ:** BLIT は ramp の CLUT 範囲が要る。guisrv は bg→fg の 8 段を CLUT 16 以降に作る（最大 30 組）。bg は同じ要求内で原点を含む直前の `RECT` の色で推定する（フォントの文字が別の色の上にあると縁の色が合わない）。`GUIS_PAL_*` 以外の色は fg 一色のマスク。
- **libgui は未対応。** `gui_text_width` と自動レイアウトは 8 画素/セル固定。クライアントは `gui_cmd.reserved0` にフォント id を入れ、幅は `guis_text_metrics` で取る。`gui_group` のハッシュが reserved0 を含まないので、フォントだけ変えても damage にならない（libgui を足すときに直す）。
- **落とし穴:**
  - `target/release/src32_testbench` が古い（12/4）と、guisrv の既存テストが「窓が原点に 2 倍で出る」失敗になる。まず `cargo build --release --bin src32_testbench`。
  - `GUISRV_DUMP` の PPM は、画素の期待（`--expect-pixel`）と違う内容に見える。TrueType のテストは確かめたい画素だけ `--expect-pixel` で見る。
  - ASCII 94 字の事前描画は SoftFloat で重い。実機（Tang）の速度は未計測。
  - TTF は guisrv のヒープ（heap hint 6 MiB）に全部載る。大きな日本語フォントは載らない（読めなければそのフォントは無効になり Unifont のまま）。
- **テスト:** `foundation/tests/guisrv` の `test_truetype_text_is_drawn_through_the_glyph_cache`。Python で最小の TTF（四角いグリフ 2 つ）を作って `/fonts/test.ttf` に置くので、システムのフォントに依存しない。16 px の縁の行のアルファ 0.8 が ramp 段 6（0x181818）になることまで見る。
