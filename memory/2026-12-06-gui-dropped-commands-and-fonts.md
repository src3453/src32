# guisrv: FIFO 満杯でコマンドが消える／タイトルバーとterminalのフォント／ボタン幅

- **部品が表示されない原因:** `sg_flush`（services/gui/main.c）は `fnd_sgc_submit` が 0 語しか入れられない（FIFO 満杯。SGC FIFO は VDP フレームごとにしか空かない）と残りを黙って捨てていた。窓に部品が多いと後半の RECT/BLIT が欠ける。今は `FND_E_WOULD_BLOCK` なら `fnd_sys_sleep(1)` で待って再送する（200 回で諦める）。
- **タイトルバー:** `draw_title` が `font_ui()` の TrueType で描く（なければ Unifont）。背景色は `title_color(w)`、閉じるボタンは FACE。
- **terminal:** TrueType があるときは行を単語に分け、各単語を桁位置（`adv['0']` × 桁）から描く。比例フォントでも桁が揃う。単語が長くはみ出すときは直前の単語の終端の後ろへ送る。窓の高さは `TROWS × line_h` で決める（Unifont のときは従来どおり 324）。
- **ボタン幅:** desktop のパネルは最小幅 96、タスクバーは最小幅なし（文字＋16）。files の Up/Prev/Next は行用の最小幅を使わない（行用は `ui()` の先頭で毎フレーム設定し直す。設定は ctx に残るので、順序に注意）。
- テスト: `foundation/tests/desktop`（About ボタン幅 96 に更新）、`foundation/tests/guisrv`。古い `src32_testbench` だと失敗するので先に release を作り直す。
- `/etc/gui.conf` の `jit_only 1` で ASCII の事前描画（pinned）をやめ、全グリフを初回使用時に LRU で描く（既定 0）。テスト: test_jit_only_draws_the_same_text_without_the_ascii_preload。
- `/etc/gui.conf` の `antialias 0` でグリフのカバレッジを 128 で二値化する（font.c の `no_aa`、既定 1=有効）。stb_truetype はヒンティングしないので、小さい px では字形が崩れやすい。テスト: test_antialias_off_makes_glyph_edges_hard。
