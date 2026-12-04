# CGE: エディタから「ビルドして実行」、アセット追加、3D プレビュー

仕様は `doc/spec_CGE.md` §13.2。

- 経路は `src/cge/game.rs`（`build_game`／`launch`）で、`cge_editor` と `cge-tool build-game|run` が共有します。Foundation は 2 回ビルドします（1 回目は `/lib/fnd.1.wal` を得るため、2 回目はゲーム入りディスク）。
- 自動起動は init の `/etc/autorun`（1 行目だけ、**絶対パスで `.wax` まで書く**。コマンド名の検索はしません）。`foundation/boot/build.py` は `--root` の `*.wax` に実行権を付けます。
- `cge::world`（ゲスト）と `src/cge/preview.rs`（ホスト）は、同じカメラと MODEL 行列の式を別々に持ちます。片方を変えたら両方直します。
- `EntityDef::default()` の `scale` は 1.0 です。derive の 0.0 に戻すと、「+ Model」で置いたモデルが見えず、VPU が不正コマンドになります。
- エミュレータの VPU は、テクスチャ番号 0 でもアップロードしていないと描けません（1×1 の白を送ります）。
- `cge_editor` にはクリップボードのバックエンドがないので貼り付けできません。フォントに日本語がないため、OS の日本語エラー文は `?` になります。
- 画面操作ツールの文字列入力（Unicode 注入や貼り付け）は `cge_editor` の入力欄に届かないことがあります。確認は 1 キーずつ送るか、相対パスの短いファイル名で行います。
- Bash の heredoc で作る Python に `\\n` を書くと実改行になることがあります。バックスラッシュを含むコードは Edit／Write で直します。

## 確認

- `cargo test --lib cge::`、`sdk/rust/cge` で `cargo test`
- `python -m unittest discover -s foundation/tests/disk`（`test_autorun_runs_once_before_the_shell`）
- `foundation/tests/shell`（`FND_MM=nommu` も）
- `cargo run --bin cge-tool -- run <project>`、またはエディタで F5。矢印キーで船が動き、Esc でシェルに戻る

## 残っている既知の問題（この作業の対象外）

- `cargo test --lib` の `cow::tests::rejects_crc_sequence_range_and_base_mismatch` は Windows で失敗します（`src/cow.rs` の `remove_file`）。
- エディタのタイル描画は、速いドラッグでセルが飛びます（カーソル下の 1 セルだけを塗るため）。
